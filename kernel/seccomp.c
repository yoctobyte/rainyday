/* Rainyday: seccomp. Strict mode (read, write, exit, rt_sigreturn, and death
   for anything else) and filters: classic BPF programs over struct
   seccomp_data, stacked (a new one goes on top, all of them run, the
   strictest answer wins), inherited by fork and clone, kept across exec.
   The answers: kill the process or the thread, SIGSYS (SYS_SECCOMP), an
   errno, the tracer (PTRACE_EVENT_SECCOMP), the listener (user
   notification), log, allow.

   User notification (ticket 0069): a filter installed with NEW_LISTENER
   comes with a descriptor, its listener. A call the filter answers
   USER_NOTIF waits until the listener's holder (a container's supervisor)
   answers it: a result, an errno, or CONTINUE (the call runs as it is);
   meanwhile the supervisor may put a descriptor of its own into the
   waiting process (ADDFD). No listener, or one closed: ENOSYS. A signal
   ends the wait with EINTR (restarted under SA_RESTART); with
   WAIT_KILLABLE_RECV, once the supervisor has the call, only a kill does.
   One listener on a process's filters at most (EBUSY), as Linux. */
#include <stdint.h>
#include <linux/audit.h>                /* (include/uapi: shared with user space) */
#include <linux/seccomp.h>
#include "ownabi.h"
#include "uabi.h"
#include "proc.h"
#include "ptrace.h"
#include "cred.h"
#include "bpf.h"
#include "errno.h"
#include "kmalloc.h"
#include "lib/string.h"
#include "uaccess.h"
#include "asm/trap.h"
#include "asm/unistd.h"

#include "fs.h"
#include "kprintf.h"
#include "ns.h"
#include "asm/clock.h"

#define RET_USER_NOTIF   SECCOMP_RET_USER_NOTIF
#define O_NONBLOCK_K 04000
#define O_CLOEXEC_K  02000000

#define RET_KILL_PROCESS SECCOMP_RET_KILL_PROCESS
#define RET_KILL_THREAD  SECCOMP_RET_KILL_THREAD
#define RET_TRAP         SECCOMP_RET_TRAP
#define RET_ERRNO        SECCOMP_RET_ERRNO
#define RET_TRACE        SECCOMP_RET_TRACE
#define RET_LOG          SECCOMP_RET_LOG
#define RET_ALLOW        SECCOMP_RET_ALLOW
#define RET_ACTION_FULL  SECCOMP_RET_ACTION_FULL
#define RET_DATA         SECCOMP_RET_DATA
#define SYS_SECCOMP 1
#define MAX_INSNS_PER_PATH 32768

struct listener;

struct sfilter {
    int refs;
    struct sfilter *prev;
    int n, total;               /* this one's instructions; with those below */
    int log;
    struct listener *l;         /* its listener (NEW_LISTENER), while open */
    struct sock_filter_k insns[];
};

/* a call waiting for the supervisor's answer: on the waiting thread's
   stack, on its listener's list until answered */
enum { N_INIT, N_SENT, N_REPLIED };
struct notif {
    uint64_t id;
    struct proc *p;
    int state;
    int linked;                 /* on the listener's list */
    struct seccomp_data d;
    int64_t val;
    int32_t error;
    uint32_t flags;
    struct notif *next;
};

struct listener {
    struct sfilter *f;          /* (a reference: the filter outlives it) */
    struct notif *head;
    uint64_t next_id;
    int killable;               /* WAIT_KILLABLE_RECV */
};


/* ---- the filters' lives ---- */

static void put(struct sfilter *f)
{
    while (f && --f->refs == 0) {
        struct sfilter *prev = f->prev;
        kfree(f);
        f = prev;
    }
}

void seccomp_fork(struct proc *c, struct proc *p)
{
    c->seccomp_mode = p->seccomp_mode;
    c->seccomp = p->seccomp;
    if (c->seccomp)
        c->seccomp->refs++;
}

void seccomp_release(struct proc *p)
{
    put(p->seccomp);
    p->seccomp = 0;
}

int seccomp_count(struct proc *p)
{
    int n = 0;
    for (struct sfilter *f = p->seccomp; f; f = f->prev)
        n++;
    return n;
}

/* ---- running them ---- */

static int data_load(const void *ctx, uint32_t k, int size, uint32_t *out)
{
    if (size != 4 || k >= sizeof(struct seccomp_data) || (k & 3))
        return 0;
    memcpy(out, (const uint8_t *)ctx + k, 4);   /* native order, as Linux */
    return 1;
}

/* the strictest answer of all the filters; the one that gave it in *which */
static uint32_t run_filters(struct proc *p, const struct seccomp_data *d, struct sfilter **which)
{
    uint32_t ret = RET_ALLOW;
    *which = 0;
    for (struct sfilter *f = p->seccomp; f; f = f->prev) {
        uint32_t r = bpf_run(f->insns, f->n, data_load, d, sizeof *d);
        if ((int32_t)(r & RET_ACTION_FULL) < (int32_t)(ret & RET_ACTION_FULL)) {
            ret = r;
            *which = f;
        }
    }
    return ret;
}

static void fill(struct seccomp_data *d, struct trapframe *tf, uint64_t nr)
{
    d->nr = (int32_t)nr;
    d->arch = ARCH_AUDIT;
    d->instruction_pointer = tf_pc(tf);
    for (int i = 0; i < 6; i++)
        d->args[i] = tf_arg_raw(tf, i);
}

/* ---- user notification ---- */

static void unlink_notif(struct listener *l, struct notif *n)
{
    for (struct notif **pp = &l->head; *pp; pp = &(*pp)->next)
        if (*pp == n) {
            *pp = n->next;
            break;
        }
    n->linked = 0;
}

/* the call waits for the listener's answer; as seccomp_enter returns */
static int notify(struct sfilter *f, const struct seccomp_data *d, struct trapframe *tf)
{
    struct listener *l = f ? f->l : 0;
    if (!l) {
        tf_set_ret(tf, (uint64_t)-ENOSYS);    /* no listener (or it is closed) */
        return 1;
    }
    struct notif n;
    memset(&n, 0, sizeof n);
    n.id = ++l->next_id;
    n.p = current;
    n.d = *d;
    n.state = N_INIT;
    n.linked = 1;
    struct notif **pp = &l->head;
    while (*pp)
        pp = &(*pp)->next;
    *pp = &n;
    wakeup(l);
    wakeup(&poll_chan);
    while (n.state != N_REPLIED) {
        int killable = n.state == N_SENT && l->killable;
        if (killable) {
            sleep_nointr(&n);
            if (current->sig_pending & SIGBIT(SIGKILL))
                goto interrupted;
        } else if (sleep_on(&n) < 0)
            goto interrupted;
    }
    if (n.flags & SECCOMP_USER_NOTIF_FLAG_CONTINUE)
        return 0;
    tf_set_ret(tf, n.error ? (uint64_t)(int64_t)n.error : (uint64_t)n.val);
    return 1;
interrupted:
    if (n.linked)
        unlink_notif(l, &n);
    if (n.state == N_REPLIED && !(current->sig_pending & SIGBIT(SIGKILL))) {
        if (n.flags & SECCOMP_USER_NOTIF_FLAG_CONTINUE)
            return 0;
        tf_set_ret(tf, n.error ? (uint64_t)(int64_t)n.error : (uint64_t)n.val);
        return 1;
    }
    wakeup(&poll_chan);                 /* (an entry the supervisor saw went) */
    tf_set_ret(tf, (uint64_t)-EINTR);
    return 1;
}

static struct notif *find(struct listener *l, uint64_t id)
{
    for (struct notif *n = l->head; n; n = n->next)
        if (n->id == id)
            return n;
    return 0;
}

/* some thread still runs under the listener's filter */
static int filter_used(struct sfilter *f)
{
    for (int i = 0; i < proc_hi; i++) {
        struct proc *t = &procs[i];
        if (t->state == P_UNUSED || t->state == P_ZOMBIE)
            continue;
        for (struct sfilter *a = t->seccomp; a; a = a->prev)
            if (a == f)
                return 1;
    }
    return 0;
}

int seccomp_listener_poll(struct file *file)
{
    struct listener *l = file->priv;
    int r = 0;
    for (struct notif *n = l->head; n; n = n->next)
        r |= n->state == N_INIT ? POLLIN : n->state == N_SENT ? POLLOUT : 0;
    if (!filter_used(l->f))
        r |= POLLHUP;
    return r;
}

void seccomp_listener_close(struct file *file)
{
    struct listener *l = file->priv;
    while (l->head) {                   /* every waiting call: ENOSYS */
        struct notif *n = l->head;
        l->head = n->next;
        n->linked = 0;
        n->state = N_REPLIED;
        n->error = -ENOSYS;
        n->flags = 0;
        wakeup(n);
    }
    l->f->l = 0;
    put(l->f);
    kfree(l);
    file->priv = 0;
}

/* a descriptor of the supervisor's put in the waiting process: at newfd
   (closing what was there) or the lowest free */
static long addfd(struct listener *l, unsigned long arg)
{
    struct seccomp_notif_addfd a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.flags & ~(uint32_t)(SECCOMP_ADDFD_FLAG_SETFD | SECCOMP_ADDFD_FLAG_SEND) ||
        a.newfd_flags & ~(uint32_t)O_CLOEXEC_K || (a.newfd && !(a.flags & SECCOMP_ADDFD_FLAG_SETFD)))
        return -EINVAL;
    struct notif *n = find(l, a.id);
    if (!n || n->state != N_SENT)
        return n ? -EINPROGRESS : -ENOENT;
    struct proc *t = n->p;
    if (!t->fdt)
        return -EBADF;
    struct file *src = fd_get((long)(int)a.srcfd);
    if (!src)
        return -EBADF;
    int cloexec = (a.newfd_flags & O_CLOEXEC_K) != 0;
    long fd;
    if (a.flags & SECCOMP_ADDFD_FLAG_SETFD) {
        uint64_t lim = t->rlim[7].cur;
        if (a.newfd >= (lim < NFILE ? lim : NFILE))
            return -EBADF;
        if (fdtab_grow(t->fdt, (int)a.newfd) < 0)
            return -ENOMEM;
        if (t->fdt->reserved[a.newfd])
            return -EBUSY;
        struct file *old = t->fdt->files[a.newfd];
        t->fdt->files[a.newfd] = file_dup(src);
        t->fdt->cloexec[a.newfd] = (uint8_t)cloexec;
        if (old)
            file_close(old);
        fd = a.newfd;
    } else {
        struct file *f = file_dup(src);
        fd = fd_install_in(t, f, cloexec);
        if (fd < 0) {
            file_close(f);
            return fd;
        }
    }
    if (a.flags & SECCOMP_ADDFD_FLAG_SEND) {
        n->val = fd;
        n->error = 0;
        n->flags = 0;
        n->state = N_REPLIED;
        unlink_notif(l, n);
        wakeup(n);
    }
    return fd;
}

long seccomp_listener_ioctl(struct file *file, uint64_t req, unsigned long arg)
{
    struct listener *l = file->priv;
    switch ((uint32_t)req) {
    case SECCOMP_IOCTL_NOTIF_RECV: {
        struct seccomp_notif u;
        if (copy_from_user(&u, arg, sizeof u))
            return -EFAULT;
        for (unsigned i = 0; i < sizeof u; i++)
            if (((uint8_t *)&u)[i])
                return -EINVAL;         /* (Linux asks for it zeroed) */
        struct notif *n;
        for (;;) {
            for (n = l->head; n && n->state != N_INIT; n = n->next)
                ;
            if (n)
                break;
            if (file->flags & O_NONBLOCK_K)
                return -EAGAIN;
            if (sleep_on(l) < 0)
                return -EINTR;
            if (!file->priv)
                return -ENOENT;
        }
        u.id = n->id;
        u.pid = (uint32_t)pid_vnr(n->p->pid);
        u.flags = 0;
        u.data = n->d;
        if (copy_to_user(arg, &u, sizeof u))
            return -EFAULT;             /* (still INIT: another RECV gets it) */
        n->state = N_SENT;
        wakeup(&poll_chan);
        return 0;
    }
    case SECCOMP_IOCTL_NOTIF_SEND: {
        struct seccomp_notif_resp r;
        if (copy_from_user(&r, arg, sizeof r))
            return -EFAULT;
        if (r.flags & ~(uint32_t)SECCOMP_USER_NOTIF_FLAG_CONTINUE)
            return -EINVAL;
        if ((r.flags & SECCOMP_USER_NOTIF_FLAG_CONTINUE) && (r.error || r.val))
            return -EINVAL;
        if (r.error > 0 || r.error < -4095)
            return -EINVAL;
        struct notif *n = find(l, r.id);
        if (!n)
            return -ENOENT;
        if (n->state != N_SENT)
            return -EINPROGRESS;
        n->val = r.val;
        n->error = -errno_in(-r.error);
        n->flags = r.flags;
        n->state = N_REPLIED;
        unlink_notif(l, n);
        wakeup(n);
        return 0;
    }
    case SECCOMP_IOCTL_NOTIF_ID_VALID:
    case 0x80082102U: {                 /* (its first number, _IOR) */
        uint64_t id;
        if (copy_from_user(&id, arg, sizeof id))
            return -EFAULT;
        struct notif *n = find(l, id);
        return n && n->state != N_REPLIED ? 0 : -ENOENT;
    }
    case SECCOMP_IOCTL_NOTIF_ADDFD:
        return addfd(l, arg);
    case SECCOMP_IOCTL_NOTIF_SET_FLAGS:
        return arg & ~(unsigned long)SECCOMP_USER_NOTIF_FD_SYNC_WAKE_UP ? -EINVAL : 0;
    }
    return -ENOTTY;
}

/* at syscall entry: 0 to run the call (as tf now says), 1 to skip it with
   tf_ret the result */
int seccomp_enter(struct trapframe *tf)
{
    struct proc *p = current;
    uint64_t nr = p->orig_nr;
    if (p->seccomp_mode == 1) {
        if (nr == __NR_read || nr == __NR_write || nr == __NR_exit || nr == __NR_rt_sigreturn)
            return 0;
        proc_kill_self(SIGKILL);
    }
    struct seccomp_data d;
    struct sfilter *which;
    fill(&d, tf, nr);
    uint32_t ret = run_filters(p, &d, &which);
    uint32_t data = ret & RET_DATA;
    switch (ret & RET_ACTION_FULL) {
    case RET_ALLOW:
    case RET_LOG:
        return 0;
    case RET_ERRNO:
        tf_set_ret(tf, (uint64_t)-(long)errno_in(data > 4095 ? 4095 : (int)data));
        return 1;
    case RET_TRAP: {
        struct ksiginfo k = { SYS_SECCOMP, 0, 0, (int32_t)nr, 0, tf_pc(tf), (int32_t)data,
                              ARCH_AUDIT, 0 };
        /* forced: unblocked, and its default if it was ignored */
        p->sig_blocked &= ~SIGBIT(SIGSYS);
        if (p->sighand->act[SIGSYS].handler == SIG_IGN)
            p->sighand->act[SIGSYS].handler = SIG_DFL;
        signal_send_info(p, SIGSYS, &k);
        return 1;                       /* rax keeps the call's number, as on Linux */
    }
    case RET_TRACE:
        arch_ptrace_syscall(tf);
        if (!p->tracer || !ptrace_event(PTRACE_EVENT_SECCOMP, data)) {
            tf_set_ret(tf, (uint64_t)-ENOSYS);      /* nobody to ask */
            return 1;
        }
        if (p->sig_pending & SIGBIT(SIGKILL))
            return 1;
        if ((int64_t)p->orig_nr == -1) {            /* the tracer skipped it */
#ifdef ARCH_SKIP_ENOSYS
            tf_set_ret(tf, (uint64_t)-ENOSYS);
#endif
            return 1;
        }
        /* the tracer may have changed the call: the filters see it again,
           and this time a TRACE answer lets it through */
        nr = p->orig_nr;
        tf_set_nr(tf, nr);
        fill(&d, tf, nr);
        ret = run_filters(p, &d, &which);
        if ((ret & RET_ACTION_FULL) == RET_TRACE || (ret & RET_ACTION_FULL) == RET_ALLOW ||
            (ret & RET_ACTION_FULL) == RET_LOG)
            return 0;
        if ((ret & RET_ACTION_FULL) == RET_ERRNO) {
            data = ret & RET_DATA;
            tf_set_ret(tf, (uint64_t)-(long)errno_in(data > 4095 ? 4095 : (int)data));
            return 1;
        }
        break;                          /* to the kills below */
    case RET_USER_NOTIF:
        return notify(which, &d, tf);
    case RET_KILL_THREAD:
        proc_kill_thread(SIGSYS);
    }
    if ((ret & RET_ACTION_FULL) == RET_KILL_THREAD)
        proc_kill_thread(SIGSYS);
    p->siginfo[SIGSYS] = (struct ksiginfo){ SYS_SECCOMP, 0, 0, (int32_t)nr, 0, tf_pc(tf), (int32_t)(ret & RET_DATA),
                                            ARCH_AUDIT, 0 };
    proc_kill_self(SIGSYS);             /* KILL_PROCESS, and what is not known */
}

/* ---- installing ---- */

/* what Linux's seccomp_check_filter allows: loads only of whole aligned
   words of seccomp_data (its length becomes the constant 64) */
static int check(struct sock_filter_k *f, int n)
{
    for (int i = 0; i < n; i++) {
        uint16_t code = f[i].code;
        switch (code) {
        case BPF_LD | BPF_W | BPF_ABS:
            if (f[i].k >= sizeof(struct seccomp_data) || (f[i].k & 3))
                return -EINVAL;
            break;
        case BPF_LD | BPF_W | BPF_LEN:
            f[i].code = BPF_LD | BPF_IMM;
            f[i].k = sizeof(struct seccomp_data);
            break;
        case BPF_LDX | BPF_W | BPF_LEN:
            f[i].code = BPF_LDX | BPF_IMM;
            f[i].k = sizeof(struct seccomp_data);
            break;
        case BPF_RET | 0x00: case BPF_RET | BPF_A:      /* K, A */
        case BPF_ALU | 0x00 | 0x00: case BPF_ALU | 0x00 | BPF_X:
        case BPF_ALU | 0x10 | 0x00: case BPF_ALU | 0x10 | BPF_X:
        case BPF_ALU | 0x20 | 0x00: case BPF_ALU | 0x20 | BPF_X:
        case BPF_ALU | 0x30 | 0x00: case BPF_ALU | 0x30 | BPF_X:
        case BPF_ALU | 0x40 | 0x00: case BPF_ALU | 0x40 | BPF_X:
        case BPF_ALU | 0x50 | 0x00: case BPF_ALU | 0x50 | BPF_X:
        case BPF_ALU | 0x60 | 0x00: case BPF_ALU | 0x60 | BPF_X:
        case BPF_ALU | 0x70 | 0x00: case BPF_ALU | 0x70 | BPF_X:
        case BPF_ALU | 0x80:
        case BPF_ALU | 0x90 | 0x00: case BPF_ALU | 0x90 | BPF_X:
        case BPF_ALU | 0xA0 | 0x00: case BPF_ALU | 0xA0 | BPF_X:
        case BPF_LD | BPF_IMM: case BPF_LDX | BPF_IMM:
        case BPF_MISC | 0x00: case BPF_MISC | 0x80:     /* TAX, TXA */
        case BPF_LD | BPF_MEM: case BPF_LDX | BPF_MEM:
        case BPF_ST: case BPF_STX:
        case BPF_JMP | 0x00:
        case BPF_JMP | 0x10 | 0x00: case BPF_JMP | 0x10 | BPF_X:
        case BPF_JMP | 0x20 | 0x00: case BPF_JMP | 0x20 | BPF_X:
        case BPF_JMP | 0x30 | 0x00: case BPF_JMP | 0x30 | BPF_X:
        case BPF_JMP | 0x40 | 0x00: case BPF_JMP | 0x40 | BPF_X:
            break;
        default:
            return -EINVAL;
        }
    }
    return 0;
}

static long set_filter(unsigned flags, unsigned long uprog)
{
    struct proc *p = current;
    if (flags & ~(unsigned)(SECCOMP_FILTER_FLAG_TSYNC | SECCOMP_FILTER_FLAG_LOG |
                            SECCOMP_FILTER_FLAG_SPEC_ALLOW | SECCOMP_FILTER_FLAG_TSYNC_ESRCH |
                            SECCOMP_FILTER_FLAG_NEW_LISTENER | SECCOMP_FILTER_FLAG_WAIT_KILLABLE_RECV))
        return -EINVAL;
    int listen = (flags & SECCOMP_FILTER_FLAG_NEW_LISTENER) != 0;
    if ((flags & SECCOMP_FILTER_FLAG_WAIT_KILLABLE_RECV) && !listen)
        return -EINVAL;
    if (listen && (flags & SECCOMP_FILTER_FLAG_TSYNC) && !(flags & SECCOMP_FILTER_FLAG_TSYNC_ESRCH))
        return -EINVAL;                 /* (TSYNC's answer would be the fd's: Linux asks for ESRCH) */
    /* the program first, then the right, as Linux: a probe with a null
       program gets EFAULT where seccomp is there (Firefox's SandboxInfo
       asks so, before it has no_new_privs: EACCES read as "no seccomp") */
    uint8_t prog[2 * UWORD];            /* struct sock_fprog */
    if (copy_from_user(prog, uprog, sizeof prog))
        return -EFAULT;
    uint16_t n;
    memcpy(&n, prog, 2);
    uint64_t insns = get_word(prog + UWORD);
    if (n < 1 || n > BPF_MAXINSNS)
        return -EINVAL;
    if (!p->no_new_privs && !capable(CAP_SYS_ADMIN))
        return -EACCES;
    struct sfilter *f = kmalloc(sizeof *f + (size_t)n * sizeof(struct sock_filter_k));
    if (!f)
        return -ENOMEM;
    if (copy_from_user(f->insns, insns, (uint64_t)n * sizeof(struct sock_filter_k))) {
        kfree(f);
        return -EFAULT;
    }
    /* (our filters looked at after the copies: another thread's TSYNC may
       have changed them meanwhile) */
    int below = p->seccomp ? p->seccomp->total : 0;
    if (below + n + 4 > MAX_INSNS_PER_PATH) {
        kfree(f);
        return -ENOMEM;
    }
    int r = bpf_check(f->insns, n);
    if (r == 0)
        r = check(f->insns, n);
    if (r < 0) {
        kfree(f);
        return r;
    }
    f->n = n;
    f->total = below + n + 4;
    f->log = (flags & SECCOMP_FILTER_FLAG_LOG) != 0;
    f->l = 0;
    long lfd = 0;
    struct file *lf = 0;
    if (listen) {
        for (struct sfilter *a = p->seccomp; a; a = a->prev)
            if (a->l) {
                kfree(f);
                return -EBUSY;          /* (one listener on the path) */
            }
        struct listener *l = kzalloc(sizeof *l);
        if (!l) {
            kfree(f);
            return -ENOMEM;
        }
        l->f = f;
        l->next_id = (uint64_t)clock_ns() << 16;    /* (ids not guessed from 1) */
        l->killable = (flags & SECCOMP_FILTER_FLAG_WAIT_KILLABLE_RECV) != 0;
        lf = kzalloc(sizeof *lf);
        if (!lf) {
            kfree(l);
            kfree(f);
            return -ENOMEM;
        }
        lf->kind = FILE_SECCOMP;
        lf->refs = 1;
        lf->flags = 2;                  /* O_RDWR */
        lf->priv = l;
        lfd = fd_install(lf, 0, 1);     /* (close-on-exec, as Linux's) */
        if (lfd < 0) {
            kfree(lf);
            kfree(l);
            kfree(f);
            return lfd;
        }
        f->l = l;
    }
    f->prev = p->seccomp;
    f->refs = 1;
    if (flags & SECCOMP_FILTER_FLAG_TSYNC) {
        /* every other thread must be on our path (no filter of its own) */
        for (int i = 0; i < proc_hi; i++) {
            struct proc *t = &procs[i];
            if (t == p || t->tgid != p->tgid || t->state == P_UNUSED || t->state == P_ZOMBIE)
                continue;
            int on_path = !t->seccomp;
            for (struct sfilter *a = p->seccomp; a && !on_path; a = a->prev)
                on_path = a == t->seccomp;
            if (!on_path) {
                if (lf) {
                    fdtab_clear(current->fdt, lfd);
                    kfree(f->l);
                    kfree(lf);
                }
                kfree(f);
                return (flags & SECCOMP_FILTER_FLAG_TSYNC_ESRCH) ? -ESRCH : t->pid;
            }
        }
        for (int i = 0; i < proc_hi; i++) {
            struct proc *t = &procs[i];
            if (t == p || t->tgid != p->tgid || t->state == P_UNUSED || t->state == P_ZOMBIE)
                continue;
            put(t->seccomp);
            f->refs++;
            t->seccomp = f;
            t->seccomp_mode = 2;
            t->no_new_privs |= p->no_new_privs;
        }
    }
    if (f->prev)
        f->prev->refs++;                /* f holds it now; p's own reference moves to f */
    put(p->seccomp);
    p->seccomp = f;
    p->seccomp_mode = 2;
    if (f->l)
        f->refs++;                      /* (the listener's) */
    return lfd;
}

long sys_seccomp(unsigned op, unsigned flags, unsigned long uargs)
{
    struct proc *p = current;
    switch (op) {
    case SECCOMP_SET_MODE_STRICT:
        if (flags || uargs)
            return -EINVAL;
        if (p->seccomp_mode == 2)
            return -EINVAL;
        p->seccomp_mode = 1;
        return 0;
    case SECCOMP_SET_MODE_FILTER:
        if (p->seccomp_mode == 1)
            return -EINVAL;
        return set_filter(flags, uargs);
    case SECCOMP_GET_ACTION_AVAIL: {
        uint32_t a;
        if (flags)
            return -EINVAL;
        if (get_user(a, uargs))
            return -EFAULT;
        switch (a) {
        case RET_KILL_PROCESS: case RET_KILL_THREAD: case RET_TRAP: case RET_ERRNO:
        case RET_TRACE: case RET_LOG: case RET_ALLOW: case RET_USER_NOTIF:
            return 0;
        }
        return -EOPNOTSUPP;
    }
    case SECCOMP_GET_NOTIF_SIZES:
        if (flags)
            return -EINVAL;
        {
            uint16_t sz[3] = { 80,      /* struct seccomp_notif */
                               24,      /* struct seccomp_notif_resp */
                               sizeof(struct seccomp_data) };
            return copy_to_user(uargs, sz, sizeof sz);
        }
    }
    return -EINVAL;
}

/* prctl(PR_SET_SECCOMP, mode, prog) */
long seccomp_prctl(uint64_t mode, uint64_t prog)
{
    if (mode == 1)
        return sys_seccomp(SECCOMP_SET_MODE_STRICT, 0, 0);
    if (mode == 2)
        return sys_seccomp(SECCOMP_SET_MODE_FILTER, 0, prog);
    return -EINVAL;
}

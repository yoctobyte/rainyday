/* Rainyday: seccomp. Strict mode (read, write, exit, rt_sigreturn, and death
   for anything else) and filters: classic BPF programs over struct
   seccomp_data, stacked (a new one goes on top, all of them run, the
   strictest answer wins), inherited by fork and clone, kept across exec.
   The answers: kill the process or the thread, SIGSYS (SYS_SECCOMP), an
   errno, the tracer (PTRACE_EVENT_SECCOMP), log, allow.

   Not here: user notification (SECCOMP_FILTER_FLAG_NEW_LISTENER, and so
   SECCOMP_RET_USER_NOTIF, which then answers ENOSYS as with no listener). */
#include <stdint.h>
#include <linux/audit.h>                /* (include/uapi: shared with user space) */
#include <linux/seccomp.h>
#include "uabi.h"
#include "proc.h"
#include "cred.h"
#include "bpf.h"
#include "errno.h"
#include "kmalloc.h"
#include "lib/string.h"
#include "uaccess.h"
#include "asm/trap.h"
#include "asm/unistd.h"

/* what Rainyday does not offer, so <linux/seccomp.h> does not define, but a
   program built against Linux's header may still pass: refused (the flag)
   or answered ENOSYS (the action), as Linux does without a listener */
#define SECCOMP_FILTER_FLAG_NEW_LISTENER (1UL << 3)
#define RET_USER_NOTIF   0x7FC00000u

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
#define PTRACE_EVENT_SECCOMP 7

struct sfilter {
    int refs;
    struct sfilter *prev;
    int n, total;               /* this one's instructions; with those below */
    int log;
    struct sock_filter_k insns[];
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
    d->arch = AUDIT_ARCH_X86_64;
    d->instruction_pointer = tf->rip;
    d->args[0] = tf->rdi, d->args[1] = tf->rsi, d->args[2] = tf->rdx;
    d->args[3] = tf->r10, d->args[4] = tf->r8, d->args[5] = tf->r9;
}

/* at syscall entry: 0 to run the call (as tf now says), 1 to skip it with
   tf->rax the result */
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
        tf->rax = (uint64_t)-(long)(data > 4095 ? 4095 : data);
        return 1;
    case RET_TRAP: {
        struct ksiginfo k = { SYS_SECCOMP, 0, 0, (int32_t)nr, 0, tf->rip, (int32_t)data,
                              AUDIT_ARCH_X86_64, 0 };
        /* forced: unblocked, and its default if it was ignored */
        p->sig_blocked &= ~SIGBIT(SIGSYS);
        if (p->sighand->act[SIGSYS].handler == SIG_IGN)
            p->sighand->act[SIGSYS].handler = SIG_DFL;
        signal_send_info(p, SIGSYS, &k);
        return 1;                       /* rax keeps the call's number, as on Linux */
    }
    case RET_TRACE:
        tf->rax = (uint64_t)-ENOSYS;
        if (!p->tracer || !ptrace_event(PTRACE_EVENT_SECCOMP, data))
            return 1;                   /* nobody to ask: ENOSYS */
        if (p->sig_pending & SIGBIT(SIGKILL))
            return 1;
        if ((int64_t)p->orig_nr == -1)
            return 1;                   /* the tracer skipped it */
        /* the tracer may have changed the call: the filters see it again,
           and this time a TRACE answer lets it through */
        nr = p->orig_nr;
        tf->rax = nr;
        fill(&d, tf, nr);
        ret = run_filters(p, &d, &which);
        if ((ret & RET_ACTION_FULL) == RET_TRACE || (ret & RET_ACTION_FULL) == RET_ALLOW ||
            (ret & RET_ACTION_FULL) == RET_LOG)
            return 0;
        if ((ret & RET_ACTION_FULL) == RET_ERRNO) {
            data = ret & RET_DATA;
            tf->rax = (uint64_t)-(long)(data > 4095 ? 4095 : data);
            return 1;
        }
        break;                          /* to the kills below */
    case RET_USER_NOTIF:
        tf->rax = (uint64_t)-ENOSYS;    /* no listener */
        return 1;
    case RET_KILL_THREAD:
        proc_kill_thread(SIGSYS);
    }
    if ((ret & RET_ACTION_FULL) == RET_KILL_THREAD)
        proc_kill_thread(SIGSYS);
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
                            SECCOMP_FILTER_FLAG_SPEC_ALLOW | SECCOMP_FILTER_FLAG_TSYNC_ESRCH))
        return -EINVAL;
    if (!p->no_new_privs && !capable(CAP_SYS_ADMIN))
        return -EACCES;
    uint8_t prog[2 * UWORD];            /* struct sock_fprog */
    if (copy_from_user(prog, uprog, sizeof prog))
        return -EFAULT;
    uint16_t n;
    memcpy(&n, prog, 2);
    uint64_t insns = get_word(prog + UWORD);
    if (n < 1 || n > BPF_MAXINSNS)
        return -EINVAL;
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
    return 0;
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
        if (flags & SECCOMP_FILTER_FLAG_NEW_LISTENER)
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
        case RET_TRACE: case RET_LOG: case RET_ALLOW:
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

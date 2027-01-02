/* Rainyday: ptrace. A tracer (a thread) traces another thread, which stops,
   in its own context and on its way back to user mode, at:
     - a signal on its way to delivery (signal-delivery-stop): the tracer
       says which signal, if any, is then delivered;
     - a group stop, once a stop signal is let through;
     - syscall entry and exit (PTRACE_SYSCALL), with SIGTRAP or, with
       PTRACE_O_TRACESYSGOOD, SIGTRAP | 0x80;
     - events, as the options ask: fork, vfork, clone (the new one is
       traced too), exec, vfork done, exit; and PTRACE_INTERRUPT's stop;
     - a single step (the trap flag) or a breakpoint (int3), as SIGTRAP.
   While stopped it sleeps; only the tracer's resume or SIGKILL ends that.
   The tracer learns of stops through wait (proc.c), and of the tracee's
   exit before its parent does. It reads and writes the tracee's registers
   (its trapframe, its saved FPU area) and memory (uvm_access).

   Not here: hardware debug registers (writes of anything but zero to DR7
   are refused, so a debugger falls back to software watchpoints), SYSEMU,
   PEEKSIGINFO, seccomp events. */
#include <stdint.h>
#include "ownabi.h"
#include "proc.h"
#include "ptrace.h"
#include "ns.h"
#include "cred.h"
#include "errno.h"
#include "kmalloc.h"
#include "uaccess.h"
#include "uabi.h"
#include "lib/string.h"
#include "asm/trap.h"
#include "asm/layout.h"

#define PTRACE_TRACEME     0
#define PTRACE_PEEKTEXT    1
#define PTRACE_PEEKDATA    2
#define PTRACE_PEEKUSER    3
#define PTRACE_POKETEXT    4
#define PTRACE_POKEDATA    5
#define PTRACE_POKEUSER    6
#define PTRACE_CONT        7
#define PTRACE_KILL        8
#define PTRACE_SINGLESTEP  9
#define PTRACE_ATTACH      16
#define PTRACE_DETACH      17
#define PTRACE_SYSCALL     24
#define PTRACE_SETOPTIONS  0x4200
#define PTRACE_GETEVENTMSG 0x4201
#define PTRACE_GETSIGINFO  0x4202
#define PTRACE_SETSIGINFO  0x4203
#define PTRACE_GETREGSET   0x4204
#define PTRACE_SETREGSET   0x4205
#define PTRACE_SEIZE       0x4206
#define PTRACE_INTERRUPT   0x4207
#define PTRACE_LISTEN      0x4208
#define PTRACE_GETSIGMASK  0x420a
#define PTRACE_SETSIGMASK  0x420b
#define PTRACE_GET_SYSCALL_INFO 0x420e

#define PTRACE_O_TRACESYSGOOD   0x01
#define PTRACE_O_EXITKILL       0x100000
#define PTRACE_O_MASK           0x3000FF

#define PTRACE_EVENT_FORK       1
#define PTRACE_EVENT_VFORK      2
#define PTRACE_EVENT_CLONE      3
#define PTRACE_EVENT_EXEC       4
#define PTRACE_EVENT_VFORK_DONE 5
#define PTRACE_EVENT_EXIT       6
#define PTRACE_EVENT_STOP       128

#define CLD_TRAPPED 4

/* ---- the tracee's side ---- */

static struct proc *tracer_of(struct proc *p)
{
    if (!p->tracer)
        return 0;
    struct proc *t = proc_find(p->tracer);
    if (!t || t->state == P_UNUSED || t->state == P_ZOMBIE) {
        p->tracer = 0;                  /* (gone without detaching: as if it had) */
        p->pt_flags = 0;
        return 0;
    }
    return t;
}

/* the tracer hears of a stop or an exit: woken in wait, and SIGCHLD */
void ptrace_notify(struct proc *p, int code, int status)
{
    struct proc *t = tracer_of(p);
    if (!t)
        return;
    struct proc *tl = proc_leader(t);
    struct ksiginfo k = { code, p->pid, (int32_t)p->uid, status, 0, 0, 0, 0, 0 };
    signal_send_process_info(tl, SIGCHLD, &k);
    wakeup(tl);
}

/* stop, until the tracer resumes it (its data: the signal to deliver) or
   SIGKILL comes; kind: what the stop is, for GETSIGINFO and the syscall
   info */
int ptrace_stop(int kind, int status)
{
    struct proc *p = current;
    if (!tracer_of(p))
        return 0;
    p->pt_kind = kind;
    p->pt_status = status;
    p->pt_reported = 0;
    p->pt_resume = 0;
    p->pt_data = 0;
    p->pt_stopped = 1;
    ptrace_notify(p, CLD_TRAPPED, (status >> 8) & 0xFF);
    while (!p->pt_resume && p->tracer && !(p->sig_pending & SIGBIT(SIGKILL)))
        sleep_nointr(&p->pt_resume);
    p->pt_stopped = 0;
    p->pt_kind = 0;
    if (p->sig_pending & SIGBIT(SIGKILL))
        return 0;
    if (p->pt_flags & PT_LISTEN) {      /* stays stopped until SIGCONT */
        while (p->tracer && !(p->sig_pending & (SIGBIT(SIGKILL) | SIGBIT(SIGCONT))) &&
               !(p->pt_flags & PT_INTERRUPT))
            sleep_nointr(&p->pt_resume);
        p->pt_flags &= ~PT_LISTEN;
    }
    return p->pt_resume ? p->pt_data : 0;
}

/* an event the options asked for: a stop with SIGTRAP | event << 8 */
int ptrace_event(int event, uint64_t msg)
{
    struct proc *p = current;
    if (!p->tracer || !(p->pt_opts & (1u << event)))
        return 0;
    p->pt_msg = msg;
    ptrace_stop(PTS_EVENT, ((SIGTRAP | (event << 8)) << 8) | 0x7F);
    return 1;
}

/* a signal on its way: the tracer may change it, or drop it (0) */
int ptrace_signal(int sig)
{
    struct proc *p = current;
    if (!tracer_of(p) || sig == SIGKILL)
        return sig;
    p->pt_sig = sig;
    p->pt_si = p->siginfo[sig];
    int r = ptrace_stop(PTS_SIGNAL, (sig << 8) | 0x7F);
    if (r <= 0 || r > NSIG)
        return 0;
    if (r != sig) {                     /* another signal: its siginfo is the tracer's or new */
        if (p->pt_si_set)
            p->siginfo[r] = p->pt_si;
        else
            siginfo_user(&p->siginfo[r], SI_USER);
    } else if (p->pt_si_set) {
        p->siginfo[r] = p->pt_si;
    }
    p->pt_si_set = 0;
    if (p->sig_blocked & SIGBIT(r)) {   /* blocked now: it waits, pending */
        p->sig_pending |= SIGBIT(r);
        return 0;
    }
    return r;
}

/* a stop signal let through: the group stop, as the tracer sees it */
void ptrace_group_stop(int sig)
{
    struct proc *p = current;
    int status = (p->pt_flags & PT_SEIZED) ? (((sig | (PTRACE_EVENT_STOP << 8)) << 8) | 0x7F)
                                           : ((sig << 8) | 0x7F);
    ptrace_stop(PTS_GROUP, status);
}

int ptrace_at_call(const struct proc *q)
{
    return q->pt_kind == PTS_SYSCALL_ENTRY || (q->pt_kind == PTS_EVENT && q->pt_status >> 16 == PTRACE_EVENT_SECCOMP);
}

/* syscall entry: 1 to skip the call (the tracer set orig_nr to -1) */
int ptrace_syscall_enter(struct trapframe *tf)
{
    struct proc *p = current;
    if (!(p->pt_flags & PT_SYSCALL) || !tracer_of(p))
        return 0;
    arch_ptrace_syscall(tf);
    int good = (p->pt_opts & PTRACE_O_TRACESYSGOOD) ? 0x80 : 0;
    ptrace_stop(PTS_SYSCALL_ENTRY, ((SIGTRAP | good) << 8) | 0x7F);
    if ((int64_t)p->orig_nr == -1) {
#ifdef ARCH_SKIP_ENOSYS                 /* (the first argument or the number was there, for the tracer to see) */
        tf_set_ret(tf, (uint64_t)-ENOSYS);
#endif
        return 1;
    }
    tf_set_nr(tf, p->orig_nr);          /* the call, as the tracer left it */
    return 0;
}

void ptrace_syscall_exit(struct trapframe *tf)
{
    struct proc *p = current;
    if ((p->pt_flags & PT_SYSCALL) && tracer_of(p)) {
        int good = (p->pt_opts & PTRACE_O_TRACESYSGOOD) ? 0x80 : 0;
        ptrace_stop(PTS_SYSCALL_EXIT, ((SIGTRAP | good) << 8) | 0x7F);
    }
    if ((p->pt_flags & PT_STEP) && tracer_of(p)) {
        struct ksiginfo k = { 2, 0, 0, 0, 0, tf_pc(tf), 0, 0, 0 };    /* TRAP_TRACE: after the syscall */
        signal_send_info(p, SIGTRAP, &k);
    }
}

/* on the way to user mode: PTRACE_INTERRUPT's stop */
void ptrace_user_return(struct trapframe *tf)
{
    struct proc *p = current;
    if (!(p->pt_flags & PT_INTERRUPT))
        return;
    p->pt_flags &= ~PT_INTERRUPT;
    if (!tracer_of(p))
        return;
    /* a call the interrupt broke runs again once the tracer lets it go on */
    if (tf_in_syscall(tf) && (long)tf_ret(tf) == -EINTR && !signal_pending(p))
        tf_syscall_again(tf, p->sys_nr);
    ptrace_stop(PTS_EVENT, ((SIGTRAP | (PTRACE_EVENT_STOP << 8)) << 8) | 0x7F);
}

/* a new process or thread: traced as well, if the options say so (or
   CLONE_PTRACE); the event for the parent to stop at, or 0 */
int ptrace_fork(struct proc *p, struct proc *c, uint64_t flags)
{
    if (!p->tracer)
        return 0;
    int event = (flags & 0x4000) ? PTRACE_EVENT_VFORK :       /* CLONE_VFORK */
                ((flags & 0xFF) == SIGCHLD && !(flags & 0x10000)) ? PTRACE_EVENT_FORK :
                PTRACE_EVENT_CLONE;
    if (!(p->pt_opts & (1u << event)) && !(flags & 0x2000))   /* CLONE_PTRACE */
        return 0;
    c->tracer = p->tracer;
    c->pt_opts = p->pt_opts;
    c->pt_flags = p->pt_flags & PT_SEIZED;
    if (c->pt_flags & PT_SEIZED) {
        c->pt_flags |= PT_INTERRUPT;    /* it starts in PTRACE_EVENT_STOP */
    } else {
        siginfo_user(&c->siginfo[SIGSTOP], SI_USER);
        c->sig_pending |= SIGBIT(SIGSTOP);
    }
    return (p->pt_opts & (1u << event)) ? event : 0;
}

/* the exit: PTRACE_EVENT_EXIT; and a tracer that goes lets its tracees go */
void ptrace_exit(struct proc *p, int wstatus)
{
    if (p->tracer)
        ptrace_event(PTRACE_EVENT_EXIT, (uint64_t)(uint32_t)wstatus);
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (q->state == P_UNUSED || q->tracer != p->pid)
            continue;
        int kill = (q->pt_opts & PTRACE_O_EXITKILL) != 0;
        q->tracer = 0;
        q->pt_flags = 0;
        q->pt_resume = 1;
        if (q->tf)
            arch_ptrace_step(q, 0);
        if (kill && q->state != P_ZOMBIE)
            signal_send(q, SIGKILL);
        wakeup(&q->pt_resume);
        if (q->state == P_ZOMBIE && q->parent)
            wakeup(q->parent);          /* its parent may reap it now */
    }
}

/* exec: the event, or (traced the old way) a SIGTRAP */
void ptrace_exec(int old_tid)
{
    struct proc *p = current;
    if (!p->tracer)
        return;
    if (p->pt_opts & (1u << PTRACE_EVENT_EXEC))
        ptrace_event(PTRACE_EVENT_EXEC, (uint64_t)old_tid);
    else if (!(p->pt_flags & PT_SEIZED))
        signal_send(p, SIGTRAP);
}

/* ---- the tracer's side ---- */

/* may current trace q: its own user's process, or root */
/* the tracee of current named pid, stopped (if it must be) */
static struct proc *tracee(int pid, int stopped, long *err)
{
    struct proc *q = proc_find_user(pid);
    if (!q || q->state == P_UNUSED || q->tracer != current->pid) {
        *err = -ESRCH;
        return 0;
    }
    if (stopped && (!q->pt_stopped || q->state == P_ZOMBIE)) {
        *err = -ESRCH;
        return 0;
    }
    return q;
}

static void resume(struct proc *q, int sig, int syscall, int step)
{
    q->pt_flags &= ~(PT_SYSCALL | PT_STEP);
    if (syscall)
        q->pt_flags |= PT_SYSCALL;
    if (step)
        q->pt_flags |= PT_STEP;
    arch_ptrace_step(q, step);
    q->pt_data = sig;
    q->pt_resume = 1;
    wakeup(&q->pt_resume);
}

/* the syscall information of the stop q is in (struct ptrace_syscall_info) */
static long syscall_info(struct proc *q, uint64_t out, uint64_t size)
{
    uint8_t info[88];
    memset(info, 0, sizeof info);
    struct trapframe *tf = q->tf;
    *(uint32_t *)(info + 4) = ARCH_AUDIT;
    *(uint64_t *)(info + 8) = tf_pc(tf);
    *(uint64_t *)(info + 16) = tf_sp(tf);
    uint64_t len = 24;
    if (q->pt_kind == PTS_SYSCALL_ENTRY) {
        info[0] = 1;
        *(uint64_t *)(info + 24) = q->orig_nr;
        for (int i = 0; i < 6; i++)
            ((uint64_t *)(info + 32))[i] = tf_arg_raw(tf, i);
        len = 80;
    } else if (q->pt_kind == PTS_SYSCALL_EXIT) {
        info[0] = 2;
        int64_t r = (int64_t)tf_ret(tf);
        *(int64_t *)(info + 24) = r < 0 && r > -4096 ? -errno_out((int)-r) : r;
        info[32] = r < 0 && r > -4096;
        len = 33;
    }
    /* (q not looked at from here) */
    if (copy_to_user(out, info, size < len ? size : len))
        return -EFAULT;
    return (long)len;
}

static long attach(int pid, int seize, uint64_t opts)
{
    struct proc *q = proc_find_user(pid);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE)
        return -ESRCH;
    if (seize && (opts & ~(uint64_t)PTRACE_O_MASK))
        return -EINVAL;
    if (q->tracer || !ptrace_may_attach(q) || proc_leader(q) == proc_leader(current))
        return -EPERM;                  /* (init too, as Linux: root's, ptrace_may_attach says) */
    q->tracer = current->pid;
    q->pt_opts = seize ? (uint32_t)opts : 0;
    q->pt_flags = seize ? PT_SEIZED : 0;
    if (!seize)
        signal_send(q, SIGSTOP);
    if (q->state == P_STOPPED) {
        /* stopped already (a group stop): a ptrace-stop before the
           attach returns, as Linux's, so the tracer may look at it at
           once (PEEKUSER, GETREGS: not ESRCH) */
        q->pt_flags |= PT_TRAPPING;
        proc_runnable(q);
        for (int i = 0; i < 100 && !q->pt_stopped && q->state != P_ZOMBIE && q->state != P_UNUSED; i++)
            sleep_nointr_until(&q->pt_resume, ticks + 1);
    }
    return 0;
}

/* a long of the tracer's */
static long word_out(uint64_t v, unsigned long at)
{
    uint8_t w[UWORD];
    put_word(w, v);
    return copy_to_user(at, w, sizeof w);
}

long sys_ptrace(long req, int pid, unsigned long addr, unsigned long data)
{
    struct proc *me = current;
    long err;
    switch (req) {
    case PTRACE_TRACEME: {
        struct proc *par = proc_leader(me)->parent;
        if (me->tracer || !par)
            return -EPERM;
        me->tracer = par->pid;
        me->pt_flags = 0;
        me->pt_opts = 0;
        return 0;
    }
    case PTRACE_ATTACH:
        return attach(pid, 0, 0);
    case PTRACE_SEIZE:
        if (addr)
            return -EIO;
        return attach(pid, 1, data);
    }

    /* What the tracer hands in is copied before the tracee is looked up;
       what it gets is made in a kernel buffer and copied out last. A user
       access may sleep, and meanwhile the tracee be killed and reaped (its
       registers are in its kernel stack, freed with it): no user access
       comes between the lookup and the last use of q (ticket 0023). */
    uint64_t in[16];                        /* a siginfo, a mask */
    long e;
    uint64_t iov[2] = { 0, 0 }, n = 0;
    uint8_t w[IOVEC_SIZE];
    uint8_t *x = 0;                          /* a register set's bytes, in or out */
    /* a register set: GETREGSET, SETREGSET (addr its type, data an iovec),
       or the arch's older requests for one (data the registers) */
    int set = req == PTRACE_SETREGSET, old = 0;
    uint64_t type = addr;
    if (arch_ptrace_old(req, &type, &set))
        old = 1, req = set ? PTRACE_SETREGSET : PTRACE_GETREGSET;
    switch (req) {
    case PTRACE_SETSIGINFO:
        if (copy_from_user(in, data, 128))
            return -EFAULT;
        break;
    case PTRACE_SETSIGMASK:
        if ((e = sigset_in(&in[0], data, addr)))
            return e;
        break;
    case PTRACE_GETREGSET:
    case PTRACE_SETREGSET: {
        long size = arch_regset_size(type);
        iov[0] = data;
        iov[1] = (uint64_t)size;
        if (!old) {
            if (copy_from_user(w, data, IOVEC_SIZE))
                return -EFAULT;
            iov[0] = get_word(w), iov[1] = get_word(w + UWORD);
        }
        if (size < 0)
            return size;
        n = iov[1] < (uint64_t)size ? iov[1] : (uint64_t)size;
        if (!(x = kzalloc((uint64_t)size)))
            return -ENOMEM;
        if (set && copy_from_user(x, iov[0], n)) {
            kfree(x);
            return -EFAULT;
        }
        break;
    }
    }

#ifdef ARCH_NO_STEP
    if (req == PTRACE_SINGLESTEP)
        return -EIO;
#endif
    int need_stop = req != PTRACE_KILL && req != PTRACE_INTERRUPT;
    struct proc *q = tracee(pid, need_stop, &err);
    if (!q) {
        kfree(x);
        return err;
    }

    /* its memory: not of one that became undumpable while traced (it exec'd
       a program the tracer may not read), without the capability */
    if ((req == PTRACE_PEEKTEXT || req == PTRACE_PEEKDATA || req == PTRACE_POKETEXT || req == PTRACE_POKEDATA) &&
        !q->dumpable && !capable(CAP_SYS_PTRACE))
        return -EIO;

    switch (req) {
    case PTRACE_PEEKTEXT:
    case PTRACE_PEEKDATA: {
        struct mm *m = mm_hold(q);
        long got = uvm_access(q, m, addr, w, UWORD, 0, 1);
        mm_drop(m);
        if (got != UWORD)
            return -EIO;
        return copy_to_user(data, w, UWORD);
    }
    case PTRACE_POKETEXT:
    case PTRACE_POKEDATA:
    {
        struct mm *m = mm_hold(q);
        put_word(w, data);
        long got = uvm_access(q, m, addr, w, UWORD, 1, 1);
        mm_drop(m);
        return got == UWORD ? 0 : -EIO;
    }
    case PTRACE_PEEKUSER: {
        uint64_t v;
        long r = arch_peekuser(q, addr, &v);
        return r ? r : word_out(v, data);
    }
    case PTRACE_POKEUSER:
        return arch_pokeuser(q, addr, data);
    case PTRACE_GETREGSET:
    case PTRACE_SETREGSET: {
        long r = 0;
        if (set) {
            r = arch_regset_set(q, type, x, n);
        } else {
            arch_regset_get(q, type, x);
            /* (q not looked at from here) */
            if (copy_to_user(iov[0], x, n) || (!old && word_out(n, data + UWORD)))
                r = -EFAULT;
        }
        kfree(x);
        return r;
    }
    case PTRACE_CONT:
    case PTRACE_SYSCALL:
    case PTRACE_SINGLESTEP:
        if (data > NSIG)
            return -EIO;
        resume(q, (int)data, req == PTRACE_SYSCALL, req == PTRACE_SINGLESTEP);
        return 0;
    case PTRACE_LISTEN:
        if (!(q->pt_flags & PT_SEIZED) || q->pt_kind != PTS_GROUP)
            return -EIO;
        q->pt_flags |= PT_LISTEN;
        resume(q, 0, 0, 0);
        return 0;
    case PTRACE_DETACH:
        if (data > NSIG)
            return -EIO;
        q->tracer = 0;
        resume(q, (int)data, 0, 0);
        q->pt_flags = 0;
        q->pt_opts = 0;
        return 0;
    case PTRACE_KILL:
        if (q->state != P_ZOMBIE)
            signal_send(q, SIGKILL);
        return 0;
    case PTRACE_INTERRUPT:
        if (!(q->pt_flags & PT_SEIZED))
            return -EIO;
        q->pt_flags |= PT_INTERRUPT;
        if (!q->pt_stopped)
            proc_wake_sleeper(q);       /* a blocking call gives up, and runs again */
        wakeup(&q->pt_resume);          /* (out of LISTEN) */
        return 0;
    case PTRACE_SETOPTIONS:
        if (data & ~(uint64_t)PTRACE_O_MASK)
            return -EINVAL;
        q->pt_opts = (uint32_t)data;
        return 0;
    case PTRACE_GETEVENTMSG:
    {
        uint64_t v = q->pt_msg;
        return word_out(v, data);
    }
    case PTRACE_GETSIGINFO: {
        if (q->pt_kind == PTS_GROUP)
            return -EINVAL;             /* how a tracer tells a group stop */
        if (q->pt_kind == PTS_SIGNAL) {
            siginfo_out(q->pt_sig, &q->pt_si, in);
            return copy_to_user(data, in, 128);
        }
        struct ksiginfo k = { SIGTRAP, 0, 0, 0, 0, 0, 0, 0, 0 };    /* syscall and event stops */
        if (q->pt_kind == PTS_SYSCALL_ENTRY || q->pt_kind == PTS_SYSCALL_EXIT)
            k.code = (q->pt_status >> 8) & 0xFF;
        else
            k.code = (q->pt_status >> 8) & 0xFFFF;
        siginfo_out(SIGTRAP, &k, in);
        return copy_to_user(data, in, 128);
    }
    case PTRACE_SETSIGINFO: {
        if (q->pt_kind != PTS_SIGNAL)
            return q->pt_kind == PTS_GROUP ? -EINVAL : 0;
        const int32_t *u = (const int32_t *)in;
        memset(&q->pt_si, 0, sizeof q->pt_si);
        q->pt_si.code = u[SI_CODE_AT];
        u += SI_FIELDS / 4;
        q->pt_si.pid = u[0];
        q->pt_si.uid = u[1];
        q->pt_si.status = u[2];
        q->pt_si.value = get_word(u + 2);
        q->pt_si.addr = get_word(u);
        q->pt_si_set = 1;
        return 0;
    }
    case PTRACE_GETSIGMASK:
        if ((e = sigset_in(&in[0], data, addr)))        /* (its size) */
            return e;
        return sigset_out(q->sig_blocked, data);
    case PTRACE_SETSIGMASK:
        q->sig_blocked = in[0] & ~(SIGBIT(SIGKILL) | SIGBIT(SIGSTOP));
        return 0;
    case PTRACE_GET_SYSCALL_INFO:
        return syscall_info(q, data, addr);
    }
    uint64_t v, at = 0;                 /* the arch's own */
    long r = arch_ptrace(q, req, addr, data, &v, &at);
    return r || !at ? r : word_out(v, at);
}

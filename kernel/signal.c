/* Rainyday: signals: sending, the mask, the alternate stack, which signal
   is delivered and how. The frame a handler is called with is the arch's
   (arch/<arch>/signal.c, arch_signal_frame and rt_sigreturn). */
#include <stdint.h>
#include "kmalloc.h"
#include "proc.h"
#include "ns.h"
#include "fs.h"
#include "cred.h"
#include "errno.h"
#include "kprintf.h"
#include "lib/string.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "asm/layout.h"
#include "uabi.h"
#include "uaccess.h"
#include "nospec.h"


#define UNBLOCKABLE (SIGBIT(SIGKILL) | SIGBIT(SIGSTOP))

static uint32_t altstack_flags(struct proc *p, uint64_t sp);
#define SS_ONSTACK    1
#define SS_DISABLE    2
#define SS_AUTODISARM (1u << 31)
#define MINSIGSTKSZ   2048

#ifndef ARCH_SIGSET_SIZE
#define ARCH_SIGSET_SIZE 8
#endif

#define STOPSIGS (SIGBIT(SIGSTOP) | SIGBIT(SIGTSTP) | SIGBIT(SIGTTIN) | SIGBIT(SIGTTOU))

static int default_ignored(int sig)
{
    return sig == SIGCHLD || sig == SIGURG || sig == SIGWINCH || sig == SIGCONT;
}

/* tell the parent a child stopped or continued */
static void job_notify(struct proc *p, int report)
{
    p->job_report = report;
    struct proc *q = p->parent;
    if (!q)
        return;
    if (q->sighand && !(q->sighand->act[SIGCHLD].flags & SA_NOCLDSTOP)) {
        struct ksiginfo k = { report == JOB_STOPPED ? 5 : 6, p->tgid, (int32_t)p->uid,
                              report == JOB_STOPPED ? p->stop_sig : SIGCONT, 0, 0, 0, 0, 0 };
        signal_send_process_info(q, SIGCHLD, &k);   /* CLD_STOPPED, CLD_CONTINUED */
    }
    wakeup(q);
}

int signal_wanted(struct proc *p, int sig)
{
    uint64_t h = p->sighand->act[sig].handler;
    return h != SIG_IGN && !(p->sig_blocked & SIGBIT(sig));
}

/* siginfo_t as Linux lays it out for x86-64: signo, errno, code, then a
   union at 16 whose shape the signal and code choose */

void siginfo_out(int sig, const struct ksiginfo *k, void *out)
{
    uint8_t *b = out, *u = b + SI_FIELDS;
    memset(b, 0, 128);
    *(int32_t *)b = sig;
    ((int32_t *)out)[SI_CODE_AT] = k->code;
    if (sig == SIGSYS && k->code == 1) {        /* SYS_SECCOMP */
        ((int32_t *)out)[SI_ERRNO_AT] = k->err;
        put_word(u, k->addr);                   /* si_call_addr */
        *(int32_t *)(u + UWORD) = k->status;    /* si_syscall */
        *(uint32_t *)(u + UWORD + 4) = k->arch; /* si_arch */
        return;
    }
    int fault = (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE ||
                 sig == SIGTRAP) && k->code > 0 && k->code < SI_KERNEL;
    if (fault) {
        put_word(u, k->addr);                   /* si_addr */
        return;
    }
    /* si_pid (as the reader's pid namespace numbers it), or a timer's id */
    *(int32_t *)u = k->code == SI_TIMER ? k->pid : k->vpid ? k->vpid : pid_vnr(k->pid);
    *(int32_t *)(u + 4) = k->uid;       /* si_uid, or si_overrun */
    if (sig == SIGCHLD && k->code > 0 && k->code < SI_KERNEL)
        *(int32_t *)(u + 8) = k->status;
    else
        put_word(u + 8, k->value);      /* si_value (word-aligned: 8 either way) */
}

/* ---- real-time signals (32 and up) queue: each sent one is taken once,
   in order, with its own facts (sigqueue's value). The first waits in
   siginfo[], the rest on rtq; taking one leaves its siginfo[] as it was
   (a signal frame, ptrace read it after), the next is moved there at the
   following take (rt_used). At most RLIMIT_SIGPENDING queued (EAGAIN
   past it), per process here, Linux's per user. ---- */

#define SIGRT_FIRST 32
#define RLIMIT_SIGPENDING_ 11

struct rtsig {
    struct rtsig *next;
    int sig;
    struct ksiginfo info;
};

static int rt_queued(struct proc *p, int sig)
{
    for (struct rtsig *q = p->rtq; q; q = q->next)
        if (q->sig == sig)
            return 1;
    return 0;
}

static void rt_pop(struct proc *p, int sig)
{
    for (struct rtsig **pp = &p->rtq; *pp; pp = &(*pp)->next)
        if ((*pp)->sig == sig) {
            struct rtsig *q = *pp;
            *pp = q->next;
            p->siginfo[sig] = q->info;
            p->rtq_n--;
            kfree(q);
            return;
        }
}

/* sig's pending ones all gone (ignored, or the process freed) */
void signal_drop_queued(struct proc *p, uint64_t set)
{
    for (struct rtsig **pp = &p->rtq; *pp;) {
        struct rtsig *q = *pp;
        if (set & SIGBIT(q->sig)) {
            *pp = q->next;
            p->rtq_n--;
            kfree(q);
        } else {
            pp = &q->next;
        }
    }
    p->rt_used &= ~set;
}

/* sig, taken: its pending bit goes unless more are queued */
static void take_one(struct proc *p, int sig)
{
    if (p->rt_used & SIGBIT(sig)) {
        rt_pop(p, sig);
        p->rt_used &= ~SIGBIT(sig);
    }
    if (sig >= SIGRT_FIRST && rt_queued(p, sig))
        p->rt_used |= SIGBIT(sig);
    else
        p->sig_pending &= ~SIGBIT(sig);
    if (p->siginfo[sig].code == SI_TIMER)   /* (its overruns: timer_getoverrun's answer now) */
        ptimer_taken(p->tgid, p->siginfo[sig].pid, p->siginfo[sig].uid);
}

/* take the lowest pending signal of set, with its facts */
int signal_take(struct proc *p, uint64_t set, struct ksiginfo *info)
{
    uint64_t ready = p->sig_pending & set;
    if (!ready)
        return 0;
    int sig = 1;
    while (!(ready & SIGBIT(sig)))
        sig++;
    take_one(p, sig);
    if (info)
        *info = p->siginfo[sig];
    return sig;
}

void siginfo_user(struct ksiginfo *k, int code)
{
    memset(k, 0, sizeof *k);
    k->code = code;
    k->pid = current ? current->tgid : 0;
    k->uid = current ? (int32_t)current->uid : 0;
}

int signal_send(struct proc *p, int sig)
{
    struct ksiginfo k;
    memset(&k, 0, sizeof k);
    k.code = SI_KERNEL;
    return signal_send_info(p, sig, &k);
}

int signal_send_info(struct proc *p, int sig, const struct ksiginfo *info)
{
    if (sig < 1 || sig > NSIG)
        return -EINVAL;
    sig = (int)array_index_nospec(sig, NSIG + 1);  /* (0163: Spectre v1; act[] is indexed by it) */
    if (!p || p->state == P_UNUSED || p->state == P_EMBRYO || p->state == P_ZOMBIE ||
        !p->sighand)                    /* exiting */
        return -ESRCH;
    /* SIGCONT continues whatever it is sent to, even when ignored; a stop
       and a continue cancel each other's pending signal */
    if (sig == SIGCONT) {
        p->sig_pending &= ~STOPSIGS;
        if (p->state == P_STOPPED) {
            proc_runnable(p);
            job_notify(p, JOB_CONTINUED);
        }
    }
    if (SIGBIT(sig) & STOPSIGS)
        p->sig_pending &= ~SIGBIT(SIGCONT);
    if (sig == SIGKILL && p->state == P_STOPPED)
        proc_runnable(p);
    /* an ignored signal is dropped, unless blocked: then it waits, for
       sigtimedwait or sigpending, as on Linux */
    uint64_t h = p->sighand->act[sig].handler;
    if (sig != SIGKILL && !(p->sig_blocked & SIGBIT(sig)) && !p->tracer &&
        (h == SIG_IGN || (h == SIG_DFL && default_ignored(sig))))
        return 0;
    if (!(p->sig_pending & SIGBIT(sig))) {
        p->siginfo[sig] = *info;        /* one of each pending: the first's facts */
        if (info->code != SI_TIMER && info->pid > 0)
            p->siginfo[sig].vpid = pid_nr_ns(info->pid, pidns_active(p));
    }
    else if (sig >= SIGRT_FIRST && info->code != SI_TIMER) {
        /* another of a real-time signal: queued behind (as Linux) */
        uint64_t lim = p->rlim[RLIMIT_SIGPENDING_].cur;
        if ((uint64_t)p->rtq_n + 1 >= lim || p->rtq_n >= 4096)
            return -EAGAIN;
        struct rtsig *q = kzalloc(sizeof *q);
        if (!q)
            return -EAGAIN;
        q->sig = sig;
        q->info = *info;
        if (info->pid > 0)
            q->info.vpid = pid_nr_ns(info->pid, pidns_active(p));
        struct rtsig **pp = &p->rtq;
        while (*pp)
            pp = &(*pp)->next;
        *pp = q;
        p->rtq_n++;
    }
    else if (info->code == SI_TIMER && p->siginfo[sig].code == SI_TIMER &&
             p->siginfo[sig].pid == info->pid)
        p->siginfo[sig].uid++;          /* the same timer again: an overrun */
    p->sig_pending |= SIGBIT(sig);
    wakeup(&poll_chan);                 /* a signalfd becomes readable */
    if ((!p->killable || sig == SIGKILL) &&
        (SIGBIT(sig) & (~p->sig_blocked | UNBLOCKABLE | p->sig_waiting)))
        proc_wake_sleeper(p);           /* interrupted: the sleep returns -EINTR */
    return 0;
}

/* a signal for a whole process goes to one of its threads: the first
   one that does not block it or waits for it (sigtimedwait), else the
   leader (the main thread: where a signalfd usually reads, the C
   library's helper threads blocking everything), else any. (Not by the
   table's order: slots are reused in any order, 0043.) */
int signal_send_process(struct proc *p, int sig)
{
    struct ksiginfo k;
    memset(&k, 0, sizeof k);
    k.code = SI_KERNEL;
    return signal_send_process_info(p, sig, &k);
}

int signal_send_process_info(struct proc *p, int sig, const struct ksiginfo *info)
{
    struct proc *any = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (q->tgid != p->tgid || q->state == P_UNUSED || q->state == P_EMBRYO ||
            q->state == P_ZOMBIE)
            continue;
        if (!(q->sig_blocked & SIGBIT(sig)) || (q->sig_waiting & SIGBIT(sig)))
            return signal_send_info(q, sig, info);
        if (!any || q->pid == q->tgid)
            any = q;
    }
    return any ? signal_send_info(any, sig, info) : -ESRCH;
}

/* a zombie leader whose threads live on (it ended with a thread's exit): its process is still there, and
   a signal for it goes to them, as on Linux */
static int zombie_group(struct proc *l)
{
    if (l->state != P_ZOMBIE)
        return 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (q != l && q->tgid == l->tgid && q->state != P_UNUSED && q->state != P_EMBRYO && q->state != P_ZOMBIE)
            return 0;
    }
    return 1;
}

static int is_leader(struct proc *q)
{
    return q->pid == q->tgid && q->state != P_UNUSED && q->state != P_EMBRYO;
}

int signal_send_group(int pgid, int sig)
{
    int found = 0;
    for (int i = 0; i < proc_hi; i++)
        if (is_leader(&procs[i]) && procs[i].pgid == pgid) {
            found = 1;
            signal_send_process(&procs[i], sig);
        }
    return found ? 0 : -ESRCH;
}

/* a user's signal to process group pgid (global): to the members the
   caller may signal, as kill(-pgid) sends; 0 if any was, else -EPERM, or
   -ESRCH if the group is empty (pidfd_send_signal's
   PIDFD_SIGNAL_PROCESS_GROUP, with its siginfo; 0: kill's) */
long signal_kill_group(int pgid, int sig, const struct ksiginfo *info)
{
    int found = 0, sent = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (!is_leader(q) || zombie_group(q) || q->pgid != pgid)
            continue;
        found = 1;
        if (!may_signal(q, sig))
            continue;
        sent = 1;
        struct ksiginfo k;
        if (info)
            k = *info;                  /* (pidfd_send_signal's, checked by it) */
        else
            siginfo_user(&k, SI_USER);
        if (sig && !signal_init_drops(q, sig))
            signal_send_process_info(q, sig, &k);
    }
    return !found ? -ESRCH : sent ? 0 : -EPERM;
}

/* a signal to deliver, or a tracer's PTRACE_INTERRUPT: either ends a
   blocking call (the interrupt's stop then runs the call again) */
int signal_pending(struct proc *p)
{
    return (p->sig_pending & (~p->sig_blocked | UNBLOCKABLE)) != 0 || (p->pt_flags & PT_INTERRUPT) || p->freeze_kick;
}

/* an init (the first one, or a pid namespace's) takes from user space
   only the signals it has handlers for; from a namespace above its own,
   SIGKILL and SIGSTOP as well. 1: drop sig, silently */
int signal_init_drops(struct proc *t, int sig)
{
    struct proc *l = proc_leader(t);
    if (!sig || !(l->tgid == 1 || pidns_is_init(l)) || l->sighand->act[sig].handler != SIG_DFL)
        return 0;
    /* a blocked signal is not dropped (as on Linux): init may take it with
       sigtimedwait, as busybox's does SIGUSR2 (poweroff) and SIGTERM */
    if ((t->sig_blocked | t->sig_waiting | l->sig_blocked | l->sig_waiting) & SIGBIT(sig))
        return 0;
    struct ns *tn = pidns_active(l), *me = pidns_active(current);
    if (tn != me && pidns_contains(me, tn) && (sig == SIGKILL || sig == SIGSTOP))
        return 0;
    return 1;
}

long sys_kill(int pid, int sig)
{
    if (sig < 0 || sig > NSIG)
        return -EINVAL;
    sig = (int)array_index_nospec(sig, NSIG + 1);  /* (0163) */
    if (pid > 0) {
        struct proc *p = proc_find_user(pid);
        if (!p)
            return -ESRCH;
        p = proc_leader(p);
        if (!may_signal(p, sig))
            return -EPERM;
        if (zombie_group(p))            /* (not reaped yet: there, as on Linux, though nothing to signal) */
            return 0;
        if (signal_init_drops(p, sig))
            return 0;
        struct ksiginfo k;
        siginfo_user(&k, SI_USER);
        return sig ? signal_send_process_info(p, sig, &k) : 0;
    }
    if (pid == 0)
        pid = -current->pgid;
    else if (pid < -1 && !(pid = -pid_global(-pid)))
        return -ESRCH;                  /* (a group the caller cannot see) */
    /* a group, or everyone (-1): those the caller may signal */
    int found = 0, sent = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (!is_leader(q) || zombie_group(q) || !pid_vnr(q->tgid) ||
            (pid == -1 ? pid_vnr(q->tgid) == 1 || q->tgid == current->tgid : q->pgid != -pid))
            continue;                   /* (-1: all the caller sees but its init and itself) */
        found = 1;
        if (!may_signal(q, sig))
            continue;
        sent = 1;
        struct ksiginfo k;
        siginfo_user(&k, SI_USER);
        if (sig && !signal_init_drops(q, sig))
            signal_send_process_info(q, sig, &k);
    }
    if (pid == -1)
        return 0;
    return !found ? -ESRCH : sent ? 0 : -EPERM;
}

static int lowest(uint64_t set)
{
    for (int s = 1; s <= NSIG; s++)
        if (set & SIGBIT(s))
            return s;
    return 0;
}

/* syscalls the SA_RESTART flag restarts after the handler */
static int restartable(const struct proc *p)
{
    if (p->no_restart)
        return 0;
    switch ((uint64_t)p->sys_nr) {
    case __NR_read: case __NR_write: case __NR_pread64: case __NR_pwrite64:
    case __NR_readv: case __NR_writev: case __NR_wait4: case __NR_waitid:
    case __NR_accept4: case __NR_recvfrom: case __NR_recvmsg:
    case __NR_sendto: case __NR_sendmsg: case __NR_flock:
#ifdef __NR_accept
    case __NR_accept:
#endif
#ifdef __NR_recv
    case __NR_recv: case __NR_send:
#endif
        return 1;
#ifdef __NR_socketcall
    case __NR_socketcall:               /* (connect through it: no_restart) */
        return 1;
#endif
    }
    return 0;
}

/* a signal that ends up ignored (or that a tracer suppressed) interrupted
   a syscall: as on Linux, the call runs again, as if never interrupted */
static void restart_quietly(struct proc *p, struct trapframe *tf)
{
    if (tf_in_syscall(tf) && (long)tf_ret(tf) == -EINTR && restartable(p))
        tf_syscall_again(tf, p->sys_nr);
}

void signal_deliver(struct trapframe *tf)
{
    struct proc *p = current;
    for (;;) {
        uint64_t ready = p->sig_pending & (~p->sig_blocked | UNBLOCKABLE);
        if (!ready) {
            if (p->has_saved_mask) {
                p->sig_blocked = p->saved_mask;
                p->has_saved_mask = 0;
            }
            return;
        }
        int sig = lowest(ready);
        take_one(p, sig);
        if (p->tracer && sig != SIGKILL) {      /* the tracer sees it first */
            sig = ptrace_signal(sig);
            if (!sig) {
                restart_quietly(p, tf);
                continue;
            }
        }
        struct k_sigaction *a = &p->sighand->act[sig];
        if (sig == SIGKILL || a->handler == SIG_DFL) {
            /* an init does not die of, or stop at, a signal it has no
               handler for: one it blocked when it came is let through
               to here, and dropped now (as on Linux); SIGKILL and SIGSTOP
               only come from a namespace above */
            struct proc *l = proc_leader(p);
            int init = l->tgid == 1 || pidns_is_init(l);
            if (sig != SIGKILL && sig != SIGSTOP && (init || default_ignored(sig))) {
                restart_quietly(p, tf);
                continue;
            }
            if (sig != SIGKILL && (SIGBIT(sig) & STOPSIGS)) {
                /* stop here; a syscall the stop interrupted runs again on
                   SIGCONT, as if nothing happened */
                if (tf_in_syscall(tf) && (long)tf_ret(tf) == -EINTR)
                    tf_syscall_again(tf, p->sys_nr);
                if (p->tracer) {        /* a traced group stop: the tracer resumes it */
                    ptrace_group_stop(sig);
                    continue;
                }
                p->stop_sig = sig;
                p->state = P_STOPPED;
                job_notify(p, JOB_STOPPED);
                sched();                /* until SIGCONT or SIGKILL, or a tracer's attach */
                if (p->tracer && (p->pt_flags & PT_TRAPPING) && !(p->sig_pending & SIGBIT(SIGKILL))) {
                    p->pt_flags &= ~PT_TRAPPING;    /* (stopped still, now for the tracer: Linux's
                                           JOBCTL_TRAP_STOP on an attach to a stopped task) */
                    ptrace_group_stop(sig);
                }
                continue;
            }
            proc_kill_self(sig);
        }
        if (a->handler == SIG_IGN) {
            restart_quietly(p, tf);
            continue;
        }
#ifndef ARCH_SIGRETURN_TRAMPOLINE
        if (!(a->flags & SA_RESTORER)) {
            if (kprintf_ratelimit())
                kprintf("rainyday: pid %d: signal %d has a handler but no restorer\n", p->pid, sig);
            proc_kill_self(sig);
        }
#endif

        /* a syscall interrupted by this signal: restart it, or report EINTR */
        if (tf_in_syscall(tf) && (long)tf_ret(tf) == -EINTR &&
            (a->flags & SA_RESTART) && restartable(p))
            tf_syscall_again(tf, p->sys_nr);

        /* the alternate stack, if the handler wants it and the thread is
           not on it already; what uc_stack shows is the setting before
           SS_AUTODISARM takes it away */
        uint64_t usp = tf_sp(tf);
        uint64_t sp = usp - USER_RED_ZONE;
        struct sig_stack uss = { p->ss_sp, p->ss_size, (int32_t)(altstack_flags(p, usp) | p->ss_flags) };
        if ((a->flags & SA_ONSTACK) && altstack_flags(p, usp) == 0) {
            sp = p->ss_sp + p->ss_size;
            if (p->ss_flags & SS_AUTODISARM) {
                p->ss_sp = p->ss_size = 0;      /* until sigreturn puts it back */
                p->ss_flags = 0;
            }
        }
        /* after sigsuspend, the mask to go back to is the one it replaced */
        uint64_t back = p->has_saved_mask ? p->saved_mask : p->sig_blocked;
        int had_saved = p->has_saved_mask;
        uint64_t ss_sp = p->ss_sp, ss_size = p->ss_size;
        int32_t ss_flags = p->ss_flags;
        p->has_saved_mask = 0;
        p->sig_frame_failed = 0;
        arch_signal_frame(p, tf, sig, a, sp, &uss, back);
        if (p->sig_frame_failed) {
            /* the frame could not be written (the stack unmapped or read
               only): as Linux's force_sigsegv, a SIGSEGV unblocked and
               not ignored goes to the program's handler for it (on its own
               stack), and a SIGSEGV whose frame failed kills */
            p->sig_frame_failed = 0;
            p->has_saved_mask = had_saved;
            p->ss_sp = ss_sp; p->ss_size = ss_size; p->ss_flags = ss_flags;
            struct k_sigaction *sa = &p->sighand->act[SIGSEGV];
            if (sig == SIGSEGV || sa->handler == SIG_IGN)
                sa->handler = SIG_DFL;
            p->sig_blocked &= ~SIGBIT(SIGSEGV);
            signal_send(p, SIGSEGV);
            continue;
        }

        p->sig_blocked |= a->mask;
        if (!(a->flags & SA_NODEFER))
            p->sig_blocked |= SIGBIT(sig);
        p->sig_blocked &= ~UNBLOCKABLE;
        if (a->flags & SA_RESETHAND)
            a->handler = 0;             /* SIG_DFL; its flags kept, as Linux's (SA_SIGINFO: sigaction01) */
        return;                         /* one at a time; the rest after sigreturn */
    }
}

/* ---- sigaltstack ---- */

/* SS_ONSTACK when sp is on the alternate stack, SS_DISABLE when there is
   none (or it is disarmed), else 0 */
static uint32_t altstack_flags(struct proc *p, uint64_t sp)
{
    if (!p->ss_size)
        return SS_DISABLE;
    return sp > p->ss_sp && sp - p->ss_sp <= p->ss_size ? SS_ONSTACK : 0;
}

void signal_set_blocked(struct proc *p, uint64_t mask)
{
    p->sig_blocked = mask & ~UNBLOCKABLE;
}

long signal_set_altstack(struct proc *p, uint64_t ss_sp, uint64_t size, uint32_t flags, uint64_t sp)
{
    if (altstack_flags(p, sp) == SS_ONSTACK)
        return -EPERM;
    uint32_t mode = flags & ~SS_AUTODISARM;
    if (mode != SS_DISABLE && mode != SS_ONSTACK && mode != 0)
        return -EINVAL;
    if (mode == SS_DISABLE) {
        ss_sp = 0;
        size = 0;
    } else if (size < MINSIGSTKSZ) {
        return -ENOMEM;
    }
    p->ss_sp = ss_sp;
    p->ss_size = size;
    p->ss_flags = flags & SS_AUTODISARM;
    return 0;
}

/* stack_t: { void *ss_sp; int ss_flags; size_t ss_size; } */
struct stack_k {
    uint64_t sp;
    int32_t flags, pad;
    uint64_t size;
};
#define STACK_T_SIZE (UWORD == 4 ? 12 : 24)
#ifdef ARCH_STACK_T_SIZE_FIRST
#define STACK_T_LEN   UWORD
#define STACK_T_FLAGS (2 * UWORD)
#else
#define STACK_T_FLAGS UWORD
#define STACK_T_LEN   (2 * UWORD)
#endif

static void stack_in(struct stack_k *s, const uint8_t *b)
{
    s->sp = get_word(b);
    memcpy(&s->flags, b + STACK_T_FLAGS, 4);
    s->size = get_word(b + STACK_T_LEN);
}

void stack_out(uint8_t *b, uint64_t sp, int32_t flags, uint64_t size)
{
    memset(b, 0, STACK_T_SIZE);
    put_word(b, sp);
    memcpy(b + STACK_T_FLAGS, &flags, 4);
    put_word(b + STACK_T_LEN, size);
}

long sys_sigaltstack(unsigned long uss, unsigned long uoss)
{
    struct proc *p = current;
    uint64_t sp = tf_sp(p->tf);
    struct stack_k old = { p->ss_sp, (int32_t)(altstack_flags(p, sp) | p->ss_flags), 0, p->ss_size };
    uint8_t b[STACK_T_SIZE];
    if (uss) {
        if (copy_from_user(b, uss, STACK_T_SIZE))
            return -EFAULT;
        struct stack_k ss;
        stack_in(&ss, b);
        long r = signal_set_altstack(p, ss.sp, ss.size, (uint32_t)ss.flags, sp);
        if (r < 0)
            return r;
    }
    if (uoss) {
        stack_out(b, old.sp, old.flags, old.size);
        if (copy_to_user(uoss, b, STACK_T_SIZE))
            return -EFAULT;
    }
    return 0;
}

/* the kernel's struct sigaction (not libc's): handler, flags, restorer
   (words; no restorer on the arches that never had one), the 64-bit mask */
#ifdef ARCH_NO_RESTORER
#define SIGACTION_WORDS 2
#else
#define SIGACTION_WORDS 3
#endif
#define SIGACTION_SIZE (SIGACTION_WORDS * UWORD + ARCH_SIGSET_SIZE)
#ifdef ARCH_SIGACTION_FLAGS_FIRST       /* (flags, handler: MIPS) */
#define SIGACTION_HANDLER UWORD
#define SIGACTION_FLAGS   0
#else
#define SIGACTION_HANDLER 0
#define SIGACTION_FLAGS   UWORD
#endif

/* a program's sigset_t: 64 signals, and on MIPS as many again that are not there */
long sigset_in(uint64_t *m, unsigned long va, uint64_t size)
{
    uint64_t v;
    if (size != ARCH_SIGSET_SIZE)
        return -EINVAL;
    if (get_user(v, va))
        return -EFAULT;
    *m = ubits(v);
    return 0;
}

long sigset_out(uint64_t m, unsigned long va)
{
    uint64_t v[ARCH_SIGSET_SIZE / 8] = { ubits(m) };
    return copy_to_user(va, v, sizeof v) ? -EFAULT : 0;
}

long sys_rt_sigaction(int sig, unsigned long act, unsigned long oact, uint64_t size)
{
    struct proc *p = current;
    if (sig < 1 || sig > NSIG || size != ARCH_SIGSET_SIZE)
        return -EINVAL;
    sig = (int)array_index_nospec(sig, NSIG + 1);  /* (0163) */
    if (act && (sig == SIGKILL || sig == SIGSTOP))
        return -EINVAL;
    uint8_t b[SIGACTION_SIZE];
    struct k_sigaction n;
    if (act) {      /* copied in before anything changes */
        if (copy_from_user(b, act, SIGACTION_SIZE))
            return -EFAULT;
        n.handler = get_word(b + SIGACTION_HANDLER);
        n.flags = get_word(b + SIGACTION_FLAGS);
        n.restorer = SIGACTION_WORDS > 2 ? get_word(b + 2 * UWORD) : 0;
        memcpy(&n.mask, b + SIGACTION_WORDS * UWORD, 8);
        n.mask = ubits(n.mask) & ~UNBLOCKABLE;
    }
    struct k_sigaction old = p->sighand->act[sig];
    if (act) {
        p->sighand->act[sig] = n;
        uint64_t h = n.handler;
        if (h == SIG_IGN || (h == SIG_DFL && default_ignored(sig))) {
            p->sig_pending &= ~SIGBIT(sig);
            signal_drop_queued(p, SIGBIT(sig));
        }
    }
    if (oact) {
        old.mask = ubits(old.mask);
        memset(b, 0, sizeof b);
        put_word(b + SIGACTION_HANDLER, old.handler);
        put_word(b + SIGACTION_FLAGS, old.flags);
        if (SIGACTION_WORDS > 2)
            put_word(b + 2 * UWORD, old.restorer);
        memcpy(b + SIGACTION_WORDS * UWORD, &old.mask, 8);
        if (copy_to_user(oact, b, SIGACTION_SIZE))
            return -EFAULT;
    }
    return 0;
}

long sys_rt_sigprocmask(int how, unsigned long set, unsigned long oset, uint64_t size)
{
    struct proc *p = current;
    if (size != ARCH_SIGSET_SIZE)
        return -EINVAL;
    uint64_t old = p->sig_blocked;
    if (set) {
        uint64_t s;
        if (sigset_in(&s, set, size))
            return -EFAULT;
        switch (how) {
        case 0: p->sig_blocked |= s; break;     /* SIG_BLOCK */
        case 1: p->sig_blocked &= ~s; break;    /* SIG_UNBLOCK */
        case 2: p->sig_blocked = s; break;      /* SIG_SETMASK */
        default: return -EINVAL;
        }
        p->sig_blocked &= ~UNBLOCKABLE;
    }
    if (oset && sigset_out(old, oset))
        return -EFAULT;
    return 0;
}

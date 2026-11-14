/* Gibux: signals. Linux x86-64 delivery: a struct rt_sigframe on the user
   stack (return address = the program's sa_restorer, a ucontext with the
   interrupted registers and signal mask, a siginfo) and the x87/SSE state
   (FXSAVE) below it; rt_sigreturn puts it all back. */
#include <stdint.h>
#include "asm/fpu.h"
#include "proc.h"
#include "ns.h"
#include "fs.h"
#include "cred.h"
#include "errno.h"
#include "kprintf.h"
#include "lib/string.h"
#include "asm/trap.h"
#include "asm/layout.h"


#define UNBLOCKABLE (SIGBIT(SIGKILL) | SIGBIT(SIGSTOP))

struct sigcontext_k {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp, rip, eflags;
    uint16_t cs, gs, fs, ss;
    uint64_t err, trapno, oldmask, cr2;
    uint64_t fpstate;
    uint64_t reserved[8];
};

struct ucontext_k {
    uint64_t uc_flags, uc_link;
    uint64_t ss_sp;
    int32_t ss_flags, pad;
    uint64_t ss_size;
    struct sigcontext_k mc;
    uint64_t sigmask;
};

struct siginfo_k {
    int32_t si_signo, si_errno, si_code, pad;
    int32_t si_pid, si_uid;
    uint8_t rest[104];
};

static uint32_t altstack_flags(struct proc *p, uint64_t sp);
static long set_altstack(struct proc *p, uint64_t ss_sp, uint64_t size, uint32_t flags, uint64_t sp);
#define SS_ONSTACK    1
#define SS_DISABLE    2
#define SS_AUTODISARM (1u << 31)
#define MINSIGSTKSZ   2048

#define UC_FP_XSTATE         1
#define UC_SIGCONTEXT_SS     2
#define UC_STRICT_RESTORE_SS 4

struct rt_sigframe {
    uint64_t pretcode;
    struct ucontext_k uc;
    struct siginfo_k info;
};

_Static_assert(sizeof(struct sigcontext_k) == 256, "sigcontext");
_Static_assert(sizeof(struct ucontext_k) == 304, "ucontext");
_Static_assert(sizeof(struct siginfo_k) == 128, "siginfo");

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
    uint8_t *b = out;
    memset(b, 0, 128);
    *(int32_t *)b = sig;
    *(int32_t *)(b + 8) = k->code;
    if (sig == SIGSYS && k->code == 1) {        /* SYS_SECCOMP */
        *(int32_t *)(b + 4) = k->err;
        *(uint64_t *)(b + 16) = k->addr;        /* si_call_addr */
        *(int32_t *)(b + 24) = k->status;       /* si_syscall */
        *(uint32_t *)(b + 28) = k->arch;        /* si_arch */
        return;
    }
    int fault = (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE ||
                 sig == SIGTRAP) && k->code > 0 && k->code < SI_KERNEL;
    if (fault) {
        *(uint64_t *)(b + 16) = k->addr;
        return;
    }
    /* si_pid (as the reader's pid namespace numbers it), or a timer's id */
    *(int32_t *)(b + 16) = k->code == SI_TIMER ? k->pid : k->vpid ? k->vpid : pid_vnr(k->pid);
    *(int32_t *)(b + 20) = k->uid;      /* si_uid, or si_overrun */
    if (sig == SIGCHLD && k->code > 0 && k->code < SI_KERNEL)
        *(int32_t *)(b + 24) = k->status;
    else
        *(uint64_t *)(b + 24) = k->value;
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
    p->sig_pending &= ~SIGBIT(sig);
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
    if (!p || p->state == P_UNUSED || p->state == P_EMBRYO || p->state == P_ZOMBIE ||
        !p->sighand)                    /* exiting */
        return -ESRCH;
    /* SIGCONT continues whatever it is sent to, even when ignored; a stop
       and a continue cancel each other's pending signal */
    if (sig == SIGCONT) {
        p->sig_pending &= ~STOPSIGS;
        if (p->state == P_STOPPED) {
            p->state = P_RUNNABLE;
            job_notify(p, JOB_CONTINUED);
        }
    }
    if (SIGBIT(sig) & STOPSIGS)
        p->sig_pending &= ~SIGBIT(SIGCONT);
    if (sig == SIGKILL && p->state == P_STOPPED)
        p->state = P_RUNNABLE;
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
    else if (info->code == SI_TIMER && p->siginfo[sig].code == SI_TIMER &&
             p->siginfo[sig].pid == info->pid)
        p->siginfo[sig].uid++;          /* the same timer again: an overrun */
    p->sig_pending |= SIGBIT(sig);
    wakeup(&poll_chan);                 /* a signalfd becomes readable */
    if (p->state == P_SLEEPING &&
        (SIGBIT(sig) & (~p->sig_blocked | UNBLOCKABLE | p->sig_waiting)))
        p->state = P_RUNNABLE;          /* interrupted: the sleep returns -EINTR */
    return 0;
}

/* a signal for a whole process goes to one of its threads: the first
   one that does not block it, else any */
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
    for (int i = 0; i < NPROC; i++) {
        struct proc *q = &procs[i];
        if (q->tgid != p->tgid || q->state == P_UNUSED || q->state == P_EMBRYO ||
            q->state == P_ZOMBIE)
            continue;
        if (!(q->sig_blocked & SIGBIT(sig)))
            return signal_send_info(q, sig, info);
        if (!any)
            any = q;
    }
    return any ? signal_send_info(any, sig, info) : -ESRCH;
}

static int is_leader(struct proc *q)
{
    return q->pid == q->tgid && q->state != P_UNUSED && q->state != P_EMBRYO;
}

int signal_send_group(int pgid, int sig)
{
    int found = 0;
    for (int i = 0; i < NPROC; i++)
        if (is_leader(&procs[i]) && procs[i].pgid == pgid) {
            found = 1;
            signal_send_process(&procs[i], sig);
        }
    return found ? 0 : -ESRCH;
}

/* a signal to deliver, or a tracer's PTRACE_INTERRUPT: either ends a
   blocking call (the interrupt's stop then runs the call again) */
int signal_pending(struct proc *p)
{
    return (p->sig_pending & (~p->sig_blocked | UNBLOCKABLE)) != 0 || (p->pt_flags & PT_INTERRUPT);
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
    if (pid > 0) {
        struct proc *p = proc_find_user(pid);
        if (!p)
            return -ESRCH;
        p = proc_leader(p);
        if (!may_signal(p, sig))
            return -EPERM;
        if (p->state == P_ZOMBIE)       /* (not reaped yet: there, as on Linux, though nothing to signal) */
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
    for (int i = 0; i < NPROC; i++) {
        struct proc *q = &procs[i];
        if (!is_leader(q) || q->state == P_ZOMBIE || !pid_vnr(q->tgid) ||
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
static int restartable(long nr)
{
    switch (nr) {
    case 0: case 1: case 17: case 18: case 19: case 20:    /* read write pread pwrite readv writev */
    case 61: case 247:                                       /* wait4 waitid */
        return 1;
    }
    return 0;
}

/* a signal that ends up ignored (or that a tracer suppressed) interrupted
   a syscall: as on Linux, the call runs again, as if never interrupted */
static void restart_quietly(struct proc *p, struct trapframe *tf)
{
    if (tf->vector == SYSCALL_VECTOR && (long)tf->rax == -EINTR && restartable(p->sys_nr)) {
        tf->rax = (uint64_t)p->sys_nr;
        tf->rip -= 2;
    }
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
        p->sig_pending &= ~SIGBIT(sig);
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
                if (tf->vector == SYSCALL_VECTOR && (long)tf->rax == -EINTR) {
                    tf->rax = (uint64_t)p->sys_nr;
                    tf->rip -= 2;
                }
                if (p->tracer) {        /* a traced group stop: the tracer resumes it */
                    ptrace_group_stop(sig);
                    continue;
                }
                p->stop_sig = sig;
                p->state = P_STOPPED;
                job_notify(p, JOB_STOPPED);
                sched();                /* until SIGCONT or SIGKILL */
                continue;
            }
            proc_kill_self(sig);
        }
        if (a->handler == SIG_IGN) {
            restart_quietly(p, tf);
            continue;
        }
        if (!(a->flags & SA_RESTORER)) {
            kprintf("gibux: pid %d: signal %d has a handler but no restorer\n", p->pid, sig);
            proc_kill_self(sig);
        }

        /* a syscall interrupted by this signal: restart it, or report EINTR */
        if (tf->vector == SYSCALL_VECTOR && (long)tf->rax == -EINTR &&
            (a->flags & SA_RESTART) && restartable(p->sys_nr)) {
            tf->rax = (uint64_t)p->sys_nr;
            tf->rip -= 2;               /* the syscall instruction again */
        }

        /* the alternate stack, if the handler wants it and the thread is
           not on it already; what uc_stack shows is the setting before
           SS_AUTODISARM takes it away */
        uint64_t sp = tf->rsp - 128;            /* the red zone */
        uint64_t uss_sp = p->ss_sp, uss_size = p->ss_size;
        int32_t uss_flags = (int32_t)(altstack_flags(p, tf->rsp) | p->ss_flags);
        if ((a->flags & SA_ONSTACK) && altstack_flags(p, tf->rsp) == 0) {
            sp = p->ss_sp + p->ss_size;
            if (p->ss_flags & SS_AUTODISARM) {
                p->ss_sp = p->ss_size = 0;      /* until sigreturn puts it back */
                p->ss_flags = 0;
            }
        }
        uint64_t top = sp;              /* the frame goes below this */
        /* the FPU state: XSAVE's area and FP_XSTATE_MAGIC2 after it, or
           FXSAVE's 512 bytes */
        sp = (sp - (fpu_xfeatures ? fpu_size + 4 : 512)) & ~63UL;
        uint64_t fp = sp;
        sp -= sizeof(struct rt_sigframe);
        sp = (sp & ~15UL) - 8;          /* as if called: rsp + 8 is 16-aligned */
        if (!uvm_range_ok(p, sp, top - sp)) {
            kprintf("gibux: pid %d: no stack for signal %d\n", p->pid, sig);
            proc_kill_self(SIGSEGV);
        }
        fpu_save(p->fx);                /* (the area is free while the process runs) */
        memcpy((void *)fp, p->fx, fpu_size);
        uint8_t *sw = (uint8_t *)fp + 464;  /* FXSAVE's software bytes: Linux's _fpx_sw_bytes */
        memset(sw, 0, 48);
        if (fpu_xfeatures) {
            uint32_t w[2] = { FP_XSTATE_MAGIC1, fpu_size + 4 };
            memcpy(sw, w, 8);
            memcpy(sw + 8, &fpu_xfeatures, 8);
            memcpy(sw + 16, &fpu_size, 4);
            uint32_t m2 = FP_XSTATE_MAGIC2;
            memcpy((uint8_t *)fp + fpu_size, &m2, 4);
        }

        struct rt_sigframe *f = (struct rt_sigframe *)sp;
        memset(f, 0, sizeof *f);
        f->pretcode = a->restorer;
        struct sigcontext_k *mc = &f->uc.mc;
        mc->r8 = tf->r8;   mc->r9 = tf->r9;   mc->r10 = tf->r10; mc->r11 = tf->r11;
        mc->r12 = tf->r12; mc->r13 = tf->r13; mc->r14 = tf->r14; mc->r15 = tf->r15;
        mc->rdi = tf->rdi; mc->rsi = tf->rsi; mc->rbp = tf->rbp; mc->rbx = tf->rbx;
        mc->rdx = tf->rdx; mc->rax = tf->rax; mc->rcx = tf->rcx; mc->rsp = tf->rsp;
        mc->rip = tf->rip; mc->eflags = tf->rflags;
        mc->cs = USER_CS;
        mc->ss = USER_DS;
        mc->trapno = tf->vector < 32 ? tf->vector : 0;
        mc->err = tf->vector < 32 ? tf->error : 0;
        /* after sigsuspend, the mask to go back to is the one it replaced */
        uint64_t back = p->has_saved_mask ? p->saved_mask : p->sig_blocked;
        p->has_saved_mask = 0;
        mc->oldmask = back;
        mc->fpstate = fp;
        f->uc.uc_flags = UC_SIGCONTEXT_SS | UC_STRICT_RESTORE_SS | (fpu_xfeatures ? UC_FP_XSTATE : 0);
        f->uc.ss_sp = uss_sp;
        f->uc.ss_size = uss_size;
        f->uc.ss_flags = uss_flags;
        f->uc.sigmask = back;
        siginfo_out(sig, &p->siginfo[sig], &f->info);

        uint64_t handler = a->handler;
        p->sig_blocked |= a->mask;
        if (!(a->flags & SA_NODEFER))
            p->sig_blocked |= SIGBIT(sig);
        p->sig_blocked &= ~UNBLOCKABLE;
        if (a->flags & SA_RESETHAND)
            memset(a, 0, sizeof *a);

        tf->rdi = (uint64_t)sig;
        tf->rsi = (uint64_t)&f->info;
        tf->rdx = (uint64_t)&f->uc;
        tf->rax = 0;
        tf->rip = handler;
        tf->rsp = sp;
        tf->rflags &= ~(uint64_t)(0x400 | 0x100);   /* DF, TF */
        tf->vector = 0;                 /* not a syscall return any more */
        fpu_restore(fpu_clean);         /* the handler starts with a clean FPU */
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

static long set_altstack(struct proc *p, uint64_t ss_sp, uint64_t size, uint32_t flags, uint64_t sp)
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

struct stack_k {
    uint64_t sp;
    int32_t flags, pad;
    uint64_t size;
};

long sys_sigaltstack(unsigned long uss, unsigned long uoss)
{
    struct proc *p = current;
    uint64_t sp = p->tf->rsp;
    struct stack_k old = { p->ss_sp, (int32_t)(altstack_flags(p, sp) | p->ss_flags), 0, p->ss_size };
    if (uss) {
        if (!uvm_range_ok(p, uss, sizeof(struct stack_k)))
            return -EFAULT;
        struct stack_k ss;
        memcpy(&ss, (const void *)uss, sizeof ss);
        long r = set_altstack(p, ss.sp, ss.size, (uint32_t)ss.flags, sp);
        if (r < 0)
            return r;
    }
    if (uoss) {
        if (!uvm_range_ok(p, uoss, sizeof(struct stack_k)))
            return -EFAULT;
        memcpy((void *)uoss, &old, sizeof old);
    }
    return 0;
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ): the red zone, the
   x87/SSE state and its alignment, the frame, the call's alignment */
uint64_t signal_frame_size(void)
{
    return 128 + (fpu_xfeatures ? fpu_size + 4 : 512) + 64 + sizeof(struct rt_sigframe) + 16;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    uint64_t ucva = tf->rsp;            /* the handler's ret popped pretcode */
    if (!uvm_range_ok(p, ucva, sizeof(struct ucontext_k)))
        proc_kill_self(SIGSEGV);
    struct ucontext_k *uc = (struct ucontext_k *)ucva;
    struct sigcontext_k *mc = &uc->mc;
    tf->r8 = mc->r8;   tf->r9 = mc->r9;   tf->r10 = mc->r10; tf->r11 = mc->r11;
    tf->r12 = mc->r12; tf->r13 = mc->r13; tf->r14 = mc->r14; tf->r15 = mc->r15;
    tf->rdi = mc->rdi; tf->rsi = mc->rsi; tf->rbp = mc->rbp; tf->rbx = mc->rbx;
    tf->rdx = mc->rdx; tf->rax = mc->rax; tf->rcx = mc->rcx; tf->rsp = mc->rsp;
    tf->rip = mc->rip;
    tf->rflags = (mc->eflags & 0x40DD5) | 0x202;   /* arithmetic flags, TF, DF, AC; IF on */
    tf->cs = USER_CS;
    tf->ss = USER_DS;
    p->sig_blocked = uc->sigmask & ~UNBLOCKABLE;
    set_altstack(p, uc->ss_sp, uc->ss_size, (uint32_t)uc->ss_flags, tf->rsp);   /* errors ignored */
    if (mc->fpstate) {
        /* the frame's FPU state, through the process's own area: an XSAVE
           image when the magic numbers say so, else FXSAVE's (and the rest
           starts clean) */
        uint64_t fp = mc->fpstate;
        if (!uvm_range_ok(p, fp, 512) || (fp & 15))
            proc_kill_self(SIGSEGV);
        uint8_t *a = p->fx;
        memset(a, 0, fpu_size);
        memcpy(a, (const void *)fp, 512);
        if (fpu_xfeatures) {
            uint32_t magic1, ext, xsize, magic2 = 0;
            uint64_t xf;
            memcpy(&magic1, a + 464, 4);
            memcpy(&ext, a + 468, 4);
            memcpy(&xf, a + 472, 8);
            memcpy(&xsize, a + 480, 4);
            int x = magic1 == FP_XSTATE_MAGIC1 && xsize >= 576 && xsize <= fpu_size &&
                    ext == xsize + 4 && uvm_range_ok(p, fp, ext);
            if (x)
                memcpy(&magic2, (const void *)(fp + xsize), 4);
            uint64_t bv = 3;            /* x87 and SSE from FXSAVE's part */
            if (x && magic2 == FP_XSTATE_MAGIC2) {
                memcpy(a + 512, (const void *)(fp + 512), xsize - 512);
                memcpy(&bv, a + 512, 8);
                bv &= xf;
            }
            memset(a + 512, 0, 8);
            memcpy(a + 512, &bv, 8);
        }
        fpu_sanitize(a);
        fpu_restore(a);
    }
    tf->vector = 0;
    return (long)tf->rax;               /* entry.S stores this into rax: unchanged */
}

long sys_rt_sigaction(int sig, unsigned long act, unsigned long oact, uint64_t size)
{
    struct proc *p = current;
    if (sig < 1 || sig > NSIG || size != 8)
        return -EINVAL;
    if (act && (sig == SIGKILL || sig == SIGSTOP))
        return -EINVAL;
    if ((act && !uvm_range_ok(p, act, sizeof(struct k_sigaction))) ||
        (oact && !uvm_range_ok(p, oact, sizeof(struct k_sigaction))))
        return -EFAULT;
    struct k_sigaction old = p->sighand->act[sig];
    if (act) {
        memcpy(&p->sighand->act[sig], (void *)act, sizeof(struct k_sigaction));
        p->sighand->act[sig].mask &= ~UNBLOCKABLE;
        uint64_t h = p->sighand->act[sig].handler;
        if (h == SIG_IGN || (h == SIG_DFL && default_ignored(sig)))
            p->sig_pending &= ~SIGBIT(sig);
    }
    if (oact)
        memcpy((void *)oact, &old, sizeof old);
    return 0;
}

long sys_rt_sigprocmask(int how, unsigned long set, unsigned long oset, uint64_t size)
{
    struct proc *p = current;
    if (size != 8)
        return -EINVAL;
    if ((set && !uvm_range_ok(p, set, 8)) || (oset && !uvm_range_ok(p, oset, 8)))
        return -EFAULT;
    uint64_t old = p->sig_blocked;
    if (set) {
        uint64_t s = *(uint64_t *)set;
        switch (how) {
        case 0: p->sig_blocked |= s; break;     /* SIG_BLOCK */
        case 1: p->sig_blocked &= ~s; break;    /* SIG_UNBLOCK */
        case 2: p->sig_blocked = s; break;      /* SIG_SETMASK */
        default: return -EINVAL;
        }
        p->sig_blocked &= ~UNBLOCKABLE;
    }
    if (oset)
        *(uint64_t *)oset = old;
    return 0;
}

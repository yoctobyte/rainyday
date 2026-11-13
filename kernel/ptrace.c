/* Gibux: ptrace. A tracer (a thread) traces another thread, which stops,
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
#include "arch/x86_64/fpu.h"
#include "proc.h"
#include "ns.h"
#include "cred.h"
#include "errno.h"
#include "kmalloc.h"
#include "lib/string.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/layout.h"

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
#define PTRACE_GETREGS     12
#define PTRACE_SETREGS     13
#define PTRACE_GETFPREGS   14
#define PTRACE_SETFPREGS   15
#define PTRACE_ATTACH      16
#define PTRACE_DETACH      17
#define PTRACE_SYSCALL     24
#define PTRACE_ARCH_PRCTL  30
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

#define NT_PRSTATUS 1
#define NT_PRFPREG  2
#define NT_X86_XSTATE 0x202

#define TF_FLAG     0x100
#define USER_FLAGS  0x00254DD5          /* CF PF AF ZF SF TF DF OF NT RF AC */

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

/* syscall entry: 1 to skip the call (the tracer set orig_rax to -1) */
int ptrace_syscall_enter(struct trapframe *tf)
{
    struct proc *p = current;
    if (!(p->pt_flags & PT_SYSCALL) || !tracer_of(p))
        return 0;
    p->pt_args[0] = tf->rdi;
    tf->rax = (uint64_t)-ENOSYS;        /* what a skipped call returns, unless set */
    int good = (p->pt_opts & PTRACE_O_TRACESYSGOOD) ? 0x80 : 0;
    ptrace_stop(PTS_SYSCALL_ENTRY, ((SIGTRAP | good) << 8) | 0x7F);
    if ((int64_t)p->orig_rax == -1)
        return 1;
    tf->rax = p->orig_rax;              /* the call, as the tracer left it */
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
        struct ksiginfo k = { 2, 0, 0, 0, 0, tf->rip, 0, 0, 0 };    /* TRAP_TRACE: after the syscall */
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
    if (tf->vector == SYSCALL_VECTOR && (long)tf->rax == -EINTR && !signal_pending(p)) {
        tf->rax = (uint64_t)p->sys_nr;
        tf->rip -= 2;
    }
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
    for (int i = 0; i < NPROC; i++) {
        struct proc *q = &procs[i];
        if (q->state == P_UNUSED || q->tracer != p->pid)
            continue;
        int kill = (q->pt_opts & PTRACE_O_EXITKILL) != 0;
        q->tracer = 0;
        q->pt_flags = 0;
        q->pt_resume = 1;
        if (q->tf)
            q->tf->rflags &= ~(uint64_t)TF_FLAG;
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
static int may_trace(struct proc *q)
{
    struct proc *me = current;
    if (q->tgid == me->tgid)
        return 0;
    if (capable(CAP_SYS_PTRACE))
        return 1;
    return q->uid == me->uid && q->euid == me->uid && q->suid == me->uid &&
           q->gid == me->gid && q->egid == me->gid && q->sgid == me->gid;
}

/* FXSAVE's part written by a debugger: MXCSR made safe; with XSAVE the
   x87 and SSE parts marked as there to be restored */
static void fpregs_set(struct proc *q)
{
    if (fpu_xfeatures) {
        uint64_t bv;
        memcpy(&bv, q->fx + 512, 8);
        bv |= 3;
        memcpy(q->fx + 512, &bv, 8);
    }
    fpu_sanitize(q->fx);
}

int ptrace_may_access(struct proc *q)
{
    return q == current || q->tgid == current->tgid || may_trace(q);
}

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
    if (step) {
        q->pt_flags |= PT_STEP;
        q->tf->rflags |= TF_FLAG;
    } else {
        q->tf->rflags &= ~(uint64_t)TF_FLAG;
    }
    q->pt_data = sig;
    q->pt_resume = 1;
    wakeup(&q->pt_resume);
}

/* user_regs_struct, in its order */
#define NREGS 27

static void regs_out(struct proc *q, uint64_t *r)
{
    struct trapframe *tf = q->tf;
    r[0] = tf->r15; r[1] = tf->r14; r[2] = tf->r13; r[3] = tf->r12;
    r[4] = tf->rbp; r[5] = tf->rbx; r[6] = tf->r11; r[7] = tf->r10;
    r[8] = tf->r9;  r[9] = tf->r8;  r[10] = tf->rax; r[11] = tf->rcx;
    r[12] = tf->rdx; r[13] = tf->rsi; r[14] = tf->rdi; r[15] = q->orig_rax;
    r[16] = tf->rip; r[17] = USER_CS; r[18] = tf->rflags; r[19] = tf->rsp;
    r[20] = USER_DS; r[21] = q->fs_base; r[22] = q->gs_base;
    r[23] = r[24] = r[25] = r[26] = 0;  /* ds es fs gs */
}

static int canonical(uint64_t a)
{
    return a < 0x800000000000UL || a >= 0xFFFF800000000000UL;
}

static long reg_in(struct proc *q, int i, uint64_t v)
{
    struct trapframe *tf = q->tf;
    switch (i) {
    case 0: tf->r15 = v; break;   case 1: tf->r14 = v; break;
    case 2: tf->r13 = v; break;   case 3: tf->r12 = v; break;
    case 4: tf->rbp = v; break;   case 5: tf->rbx = v; break;
    case 6: tf->r11 = v; break;   case 7: tf->r10 = v; break;
    case 8: tf->r9 = v; break;    case 9: tf->r8 = v; break;
    case 10: tf->rax = v; break;  case 11: tf->rcx = v; break;
    case 12: tf->rdx = v; break;  case 13: tf->rsi = v; break;
    case 14: tf->rdi = v; break;  case 15: q->orig_rax = v; break;
    case 16:
        if (!canonical(v) || v >= USER_TOP)
            return -EIO;
        tf->rip = v;
        break;
    case 18: tf->rflags = (tf->rflags & ~(uint64_t)USER_FLAGS) | (v & USER_FLAGS); break;
    case 19: tf->rsp = v; break;
    case 21:
        if (!canonical(v) || v >= USER_TOP)
            return -EIO;
        q->fs_base = v;
        break;
    case 22:
        if (!canonical(v) || v >= USER_TOP)
            return -EIO;
        q->gs_base = v;
        break;
    case 17: case 20:                   /* cs, ss: only what they are */
        if (v != (i == 17 ? USER_CS : USER_DS))
            return -EIO;
        break;
    default:                            /* ds es fs gs: zero */
        if (v)
            return -EIO;
    }
    return 0;
}

static long regs_in(struct proc *q, const uint64_t *r)
{
    for (int i = 0; i < NREGS; i++) {
        if (i == 17 || i == 20 || i >= 23)
            continue;                   /* selectors as they are */
        long e = reg_in(q, i, r[i]);
        if (e < 0)
            return e;
    }
    return 0;
}

#define DEBUGREG_OFF 848                /* offsetof(struct user, u_debugreg) */

static long peekuser(struct proc *q, uint64_t off, uint64_t *v)
{
    if (off & 7)
        return -EIO;
    if (off < NREGS * 8) {
        uint64_t r[NREGS];
        regs_out(q, r);
        *v = r[off / 8];
        return 0;
    }
    if (off >= DEBUGREG_OFF && off < DEBUGREG_OFF + 64) {
        *v = q->pt_dr[(off - DEBUGREG_OFF) / 8];
        return 0;
    }
    if (off < 928) {                    /* sizeof(struct user) */
        *v = 0;
        return 0;
    }
    return -EIO;
}

static long pokeuser(struct proc *q, uint64_t off, uint64_t v)
{
    if (off & 7)
        return -EIO;
    if (off < NREGS * 8)
        return reg_in(q, (int)(off / 8), v);
    if (off >= DEBUGREG_OFF && off < DEBUGREG_OFF + 64) {
        int i = (int)((off - DEBUGREG_OFF) / 8);
        if (i == 7 && (v & 0xFF))
            return -EIO;                /* no hardware breakpoints here */
        if (i == 4 || i == 5)
            return -EIO;
        q->pt_dr[i] = v;
        return 0;
    }
    return -EIO;
}

/* the syscall information of the stop q is in (struct ptrace_syscall_info) */
static long syscall_info(struct proc *q, uint8_t *out, uint64_t size)
{
    uint8_t info[88];
    memset(info, 0, sizeof info);
    struct trapframe *tf = q->tf;
    *(uint32_t *)(info + 4) = 0xC000003E;   /* AUDIT_ARCH_X86_64 */
    *(uint64_t *)(info + 8) = tf->rip;
    *(uint64_t *)(info + 16) = tf->rsp;
    uint64_t len = 24;
    if (q->pt_kind == PTS_SYSCALL_ENTRY) {
        info[0] = 1;
        *(uint64_t *)(info + 24) = q->orig_rax;
        uint64_t a[6] = { tf->rdi, tf->rsi, tf->rdx, tf->r10, tf->r8, tf->r9 };
        memcpy(info + 32, a, sizeof a);
        len = 80;
    } else if (q->pt_kind == PTS_SYSCALL_EXIT) {
        info[0] = 2;
        *(int64_t *)(info + 24) = (int64_t)tf->rax;
        info[32] = (int64_t)tf->rax < 0 && (int64_t)tf->rax > -4096;
        len = 33;
    }
    memcpy(out, info, size < len ? size : len);
    return (long)len;
}

static long attach(int pid, int seize, uint64_t opts)
{
    struct proc *q = proc_find_user(pid);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE)
        return -ESRCH;
    if (seize && (opts & ~(uint64_t)PTRACE_O_MASK))
        return -EINVAL;
    if (q->tracer || !may_trace(q) || q->pid == 1)
        return -EPERM;
    q->tracer = current->pid;
    q->pt_opts = seize ? (uint32_t)opts : 0;
    q->pt_flags = seize ? PT_SEIZED : 0;
    if (!seize)
        signal_send(q, SIGSTOP);
    return 0;
}

long sys_ptrace(long req, int pid, uint64_t addr, uint64_t data)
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

    int need_stop = req != PTRACE_KILL && req != PTRACE_INTERRUPT;
    struct proc *q = tracee(pid, need_stop, &err);
    if (!q)
        return err;

    switch (req) {
    case PTRACE_PEEKTEXT:
    case PTRACE_PEEKDATA: {
        uint64_t v;
        if (!uvm_range_ok(me, data, 8))
            return -EFAULT;
        if (uvm_access(q, addr, &v, 8, 0, 1) != 8)
            return -EIO;
        *(uint64_t *)data = v;
        return 0;
    }
    case PTRACE_POKETEXT:
    case PTRACE_POKEDATA:
        return uvm_access(q, addr, &data, 8, 1, 1) == 8 ? 0 : -EIO;
    case PTRACE_PEEKUSER: {
        uint64_t v;
        if (!uvm_range_ok(me, data, 8))
            return -EFAULT;
        long r = peekuser(q, addr, &v);
        if (r == 0)
            *(uint64_t *)data = v;
        return r;
    }
    case PTRACE_POKEUSER:
        return pokeuser(q, addr, data);
    case PTRACE_GETREGS:
        if (!uvm_range_ok(me, data, NREGS * 8))
            return -EFAULT;
        regs_out(q, (uint64_t *)data);
        return 0;
    case PTRACE_SETREGS:
        if (!uvm_range_ok(me, data, NREGS * 8))
            return -EFAULT;
        return regs_in(q, (const uint64_t *)data);
    case PTRACE_GETFPREGS:
        if (!uvm_range_ok(me, data, 512))
            return -EFAULT;
        memcpy((void *)data, q->fx, 512);
        return 0;
    case PTRACE_SETFPREGS:
        if (!uvm_range_ok(me, data, 512))
            return -EFAULT;
        memcpy(q->fx, (const void *)data, 512);
        fpregs_set(q);
        return 0;
    case PTRACE_GETREGSET:
    case PTRACE_SETREGSET: {
        if (!uvm_range_ok(me, data, 16))
            return -EFAULT;
        uint64_t *iov = (uint64_t *)data;
        uint64_t size = addr == NT_PRSTATUS ? NREGS * 8 : addr == NT_PRFPREG ? 512 :
                        addr == NT_X86_XSTATE && fpu_xfeatures ? fpu_size : 0;
        if (!size)
            return addr == NT_X86_XSTATE ? -ENODEV : -EINVAL;
        uint64_t n = iov[1] < size ? iov[1] : size;
        if (!uvm_range_ok(me, iov[0], n))
            return -EFAULT;
        if (addr == NT_X86_XSTATE) {
            /* XSAVE's image; its software bytes carry XCR0, where gdb looks */
            if (req == PTRACE_GETREGSET) {
                uint8_t *out = (uint8_t *)iov[0];
                memcpy(out, q->fx, n);
                if (n >= 512) {
                    memset(out + 464, 0, 48);
                    memcpy(out + 464, &fpu_xfeatures, 8);
                }
                iov[1] = n;
                return 0;
            }
            if (n < 576)
                return -EINVAL;
            memcpy(q->fx, (const void *)iov[0], n);
            fpu_sanitize(q->fx);
            return 0;
        }
        uint8_t buf[512];
        if (addr == NT_PRSTATUS)
            regs_out(q, (uint64_t *)buf);
        else
            memcpy(buf, q->fx, 512);
        if (req == PTRACE_GETREGSET) {
            memcpy((void *)iov[0], buf, n);
            iov[1] = n;
            return 0;
        }
        memcpy(buf, (const void *)iov[0], n);
        if (addr == NT_PRFPREG) {
            memcpy(q->fx, buf, 512);
            fpregs_set(q);
            return 0;
        }
        return regs_in(q, (const uint64_t *)buf);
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
        if (q->state == P_SLEEPING && !q->pt_stopped)
            q->state = P_RUNNABLE;      /* a blocking call gives up, and runs again */
        wakeup(&q->pt_resume);          /* (out of LISTEN) */
        return 0;
    case PTRACE_SETOPTIONS:
        if (data & ~(uint64_t)PTRACE_O_MASK)
            return -EINVAL;
        q->pt_opts = (uint32_t)data;
        return 0;
    case PTRACE_GETEVENTMSG:
        if (!uvm_range_ok(me, data, 8))
            return -EFAULT;
        *(uint64_t *)data = q->pt_msg;
        return 0;
    case PTRACE_GETSIGINFO: {
        if (!uvm_range_ok(me, data, 128))
            return -EFAULT;
        if (q->pt_kind == PTS_GROUP)
            return -EINVAL;             /* how a tracer tells a group stop */
        if (q->pt_kind == PTS_SIGNAL) {
            siginfo_out(q->pt_sig, &q->pt_si, (void *)data);
            return 0;
        }
        struct ksiginfo k = { SIGTRAP, 0, 0, 0, 0, 0, 0, 0, 0 };    /* syscall and event stops */
        if (q->pt_kind == PTS_SYSCALL_ENTRY || q->pt_kind == PTS_SYSCALL_EXIT)
            k.code = (q->pt_status >> 8) & 0xFF;
        else
            k.code = (q->pt_status >> 8) & 0xFFFF;
        siginfo_out(SIGTRAP, &k, (void *)data);
        return 0;
    }
    case PTRACE_SETSIGINFO: {
        if (!uvm_range_ok(me, data, 128))
            return -EFAULT;
        if (q->pt_kind != PTS_SIGNAL)
            return q->pt_kind == PTS_GROUP ? -EINVAL : 0;
        const int32_t *u = (const int32_t *)data;
        memset(&q->pt_si, 0, sizeof q->pt_si);
        q->pt_si.code = u[2];
        q->pt_si.pid = u[4];
        q->pt_si.uid = u[5];
        q->pt_si.status = u[6];
        q->pt_si.value = *(const uint64_t *)(data + 24);
        q->pt_si.addr = *(const uint64_t *)(data + 16);
        q->pt_si_set = 1;
        return 0;
    }
    case PTRACE_GETSIGMASK:
        if (addr != 8)
            return -EINVAL;
        if (!uvm_range_ok(me, data, 8))
            return -EFAULT;
        *(uint64_t *)data = q->sig_blocked;
        return 0;
    case PTRACE_SETSIGMASK:
        if (addr != 8)
            return -EINVAL;
        if (!uvm_range_ok(me, data, 8))
            return -EFAULT;
        q->sig_blocked = *(const uint64_t *)data & ~(SIGBIT(SIGKILL) | SIGBIT(SIGSTOP));
        return 0;
    case PTRACE_GET_SYSCALL_INFO:
        if (!uvm_range_ok(me, data, addr))
            return -EFAULT;
        return syscall_info(q, (uint8_t *)data, addr);
    case PTRACE_ARCH_PRCTL:
        if (data == 0x1003 || data == 0x1004) {     /* ARCH_GET_FS, ARCH_GET_GS */
            if (!uvm_range_ok(me, addr, 8))
                return -EFAULT;
            *(uint64_t *)addr = data == 0x1003 ? q->fs_base : q->gs_base;
            return 0;
        }
        if (data == 0x1002 || data == 0x1001)       /* ARCH_SET_FS, ARCH_SET_GS */
            return reg_in(q, data == 0x1002 ? 21 : 22, addr);
        return -EINVAL;
    }
    return -EIO;
}

/* process_vm_readv, process_vm_writev: between this process's iovecs and
   another's, as a debugger may */
long sys_process_vm(int pid, uint64_t liov, uint64_t lcnt, uint64_t riov, uint64_t rcnt,
                    uint64_t flags, int write)
{
    if (flags)
        return -EINVAL;
    if (lcnt > 1024 || rcnt > 1024)
        return -EINVAL;
    struct proc *q = proc_find_user(pid);
    if (!q || q->state == P_UNUSED || q->state == P_ZOMBIE || !q->mm)
        return -ESRCH;
    q = proc_leader(q);
    if (!ptrace_may_access(q))
        return -EPERM;
    if (!uvm_range_ok(current, liov, lcnt * 16) || !uvm_range_ok(current, riov, rcnt * 16))
        return -EFAULT;
    const uint64_t *l = (const uint64_t *)liov, *r = (const uint64_t *)riov;
    uint64_t li = 0, loff = 0, ri = 0, roff = 0;
    long total = 0;
    char buf[512];
    while (li < lcnt && ri < rcnt) {
        uint64_t lleft = l[li * 2 + 1] - loff, rleft = r[ri * 2 + 1] - roff;
        if (!lleft) {
            li++;
            loff = 0;
            continue;
        }
        if (!rleft) {
            ri++;
            roff = 0;
            continue;
        }
        uint64_t n = lleft < rleft ? lleft : rleft;
        if (n > sizeof buf)
            n = sizeof buf;
        uint64_t la = l[li * 2] + loff, ra = r[ri * 2] + roff;
        if (!uvm_range_ok(current, la, n))
            return total ? total : -EFAULT;
        long got;
        if (write) {
            memcpy(buf, (const void *)la, n);
            got = uvm_access(q, ra, buf, n, 1, 0);
        } else {
            got = uvm_access(q, ra, buf, n, 0, 0);
            if (got > 0)
                memcpy((void *)la, buf, (uint64_t)got);
        }
        if (got <= 0)
            return total ? total : -EFAULT;
        total += got;
        loff += (uint64_t)got;
        roff += (uint64_t)got;
        if ((uint64_t)got < n)
            break;
    }
    return total;
}

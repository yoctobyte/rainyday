/* Rainyday arm: a signal handler's frame, Linux's (arch/arm/include/uapi/asm/
   sigcontext.h, ucontext.h): a siginfo, a ucontext with the interrupted
   registers and signal mask, and in its room for coprocessors the VFP
   registers. For a handler without SA_SIGINFO Linux leaves the siginfo out, and
   the C libraries' restorer for it calls sigreturn, not rt_sigreturn. The
   handler returns to sa_restorer (glibc and musl give one on
   ARM); without one the signal kills. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../uaccess.h"
#include "arm.h"

#define VFP_MAGIC 0x56465001u

struct sigcontext_k {
    uint32_t trap_no, error_code, oldmask;
    uint32_t r[13], sp, lr, pc, cpsr;
    uint32_t fault_address;
};

struct vfp_k {
    uint32_t magic, size;
    uint64_t d[32];
    uint32_t fpscr, pad;
    uint32_t fpexc, fpinst, fpinst2, pad2;
};

struct frame_k {
    uint8_t info[128];
    uint32_t uc_flags, uc_link;
    uint32_t ss_sp, ss_flags, ss_size;
    struct sigcontext_k mc;
    uint32_t sigmask[2];
    uint8_t unused[120];                /* (room for 1024 signals) */
    struct vfp_k vfp;                   /* the first of uc_regspace's records */
    uint32_t end;                       /* no more */
    uint8_t rest[512 - sizeof(struct vfp_k) - 4];
    uint32_t retcode[4];                /* (where old kernels put code; unused) */
};

_Static_assert(sizeof(struct sigcontext_k) == 84, "sigcontext");
_Static_assert(sizeof(struct vfp_k) == 288, "vfp_sigframe");
_Static_assert(__builtin_offsetof(struct frame_k, sigmask) - 128 == 104, "ucontext");
_Static_assert(__builtin_offsetof(struct frame_k, vfp) - 128 == 232, "ucontext");
_Static_assert(sizeof(struct frame_k) == 128 + 744 + 16, "rt_sigframe");

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    if (!(a->flags & SA_RESTORER)) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: signal %d has a handler but no restorer\n", p->pid, sig);
        proc_kill_self(sig);
    }
    uint32_t handler = (uint32_t)a->handler, fsp = ((uint32_t)sp - sizeof(struct frame_k)) & ~7u;
    struct frame_k f;
    memset(&f, 0, sizeof f);
    siginfo_out(sig, &p->siginfo[sig], f.info);
    f.ss_sp = (uint32_t)uss->sp;
    f.ss_flags = (uint32_t)uss->flags;
    f.ss_size = (uint32_t)uss->size;
    f.sigmask[0] = f.mc.oldmask = (uint32_t)back;
    f.sigmask[1] = (uint32_t)(back >> 32);
    if (tf->vector == VEC_PABT || tf->vector == VEC_DABT) {
        f.mc.trap_no = 14;              /* (what Linux says of a fault) */
        f.mc.error_code = tf->fsr;
        f.mc.fault_address = tf->far;
    }
    memcpy(f.mc.r, tf->r, sizeof f.mc.r);
    f.mc.sp = tf->sp;
    f.mc.lr = tf->lr;
    f.mc.pc = tf->pc;
    f.mc.cpsr = tf->cpsr;
    fpu_save(p->arch.fp);
    f.vfp.magic = VFP_MAGIC;
    f.vfp.size = sizeof f.vfp;
    memcpy(f.vfp.d, p->arch.fp->d, sizeof f.vfp.d);
    f.vfp.fpscr = p->arch.fp->fpscr;
    f.vfp.fpexc = 1u << 30;
    uint32_t skip = a->flags & 4 ? 0 : sizeof f.info;   /* SA_SIGINFO */
    fsp += skip;
    if (skip)
        f.uc_flags = 0x5AC3C35A;        /* (Linux's mark of this form) */
    if (copy_to_user(fsp, (uint8_t *)&f + skip, sizeof f - skip)) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
        p->sig_frame_failed = 1;        /* (signal_deliver makes it a SIGSEGV) */
        return;
    }
    tf->r[0] = (uint32_t)sig;
    if (!skip) {
        tf->r[1] = fsp;                 /* its siginfo, its ucontext */
        tf->r[2] = fsp + sizeof f.info;
    }
    tf->lr = (uint32_t)a->restorer;
    tf->sp = fsp;
    tf->pc = handler & ~1u;
    tf->cpsr = PSR_USR | (tf->cpsr & PSR_USER & ~(PSR_IT | PSR_T | 0x200)) | (handler & 1 ? PSR_T : 0);
    tf->vector = VEC_IRQ;               /* not a system call's return any more */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return sizeof(struct frame_k) + 8;
}

static long sigreturn(struct trapframe *tf, uint32_t skip)
{
    struct proc *p = current;
    struct frame_k f;
    if ((tf->sp & 7) || copy_from_user((uint8_t *)&f + skip, tf->sp, sizeof f - skip))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    if ((f.mc.cpsr & 0x1CF) != 0 || f.vfp.magic != VFP_MAGIC || f.vfp.size != sizeof f.vfp)
        proc_kill_self(SIGSEGV);        /* (not user mode, or with interrupts masked) */
    memcpy(tf->r, f.mc.r, sizeof tf->r);
    tf->sp = f.mc.sp;
    tf->lr = f.mc.lr;
    tf->pc = f.mc.pc;
    tf->cpsr = PSR_USR | (f.mc.cpsr & PSR_USER);
    signal_set_blocked(p, f.sigmask[0] | (uint64_t)f.sigmask[1] << 32);
    signal_set_altstack(p, f.ss_sp, f.ss_size, f.ss_flags, tf->sp);     /* errors ignored */
    memcpy(p->arch.fp->d, f.vfp.d, sizeof f.vfp.d);
    p->arch.fp->fpscr = f.vfp.fpscr;
    fpu_restore(p->arch.fp);
    tf->vector = VEC_IRQ;
    return (long)tf->r[0];              /* entry.S stores this into r0: unchanged */
}

long sys_rt_sigreturn(struct trapframe *tf) { return sigreturn(tf, 0); }
long arm_sigreturn(struct trapframe *tf) { return sigreturn(tf, 128); }        /* (no siginfo in the frame) */

/* Rainyday aarch64: a signal handler's frame, Linux's (arch/arm64/include/
   uapi/asm/sigcontext.h): a siginfo, a ucontext with the interrupted
   registers and signal mask, and in its 4 KiB of room for the rest the
   FP/SIMD registers and, for a fault, its syndrome; above it a frame
   record, so a debugger walks through. The handler returns to sa_restorer
   or, as with Linux, the vDSO's rt_sigreturn. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "asm/vdso.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../vdso.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../uaccess.h"

#define FPSIMD_MAGIC 0x46508001u
#define ESR_MAGIC    0x45535201u

struct sigcontext_k {
    uint64_t fault_address, regs[31], sp, pc, pstate, pad;
    /* then 4096 bytes of { magic, size, ... } records, the last { 0, 0 } */
};

struct ucontext_k {
    uint64_t uc_flags, uc_link;
    uint64_t ss_sp;
    int32_t ss_flags, pad;
    uint64_t ss_size;
    uint64_t sigmask;
    uint8_t unused[120];                /* (room for 1024 signals) */
    uint64_t align;
    struct sigcontext_k mc;
};

struct fpsimd_k {
    uint32_t magic, size, fpsr, fpcr;
    uint64_t v[64];
};

struct esr_k {
    uint32_t magic, size;
    uint64_t esr;
};

struct frame_head {
    uint8_t info[128];
    struct ucontext_k uc;
};

#define RECORDS     sizeof(struct frame_head)           /* where they start */
#define FRAME_SIZE  (RECORDS + 4096)

_Static_assert(sizeof(struct sigcontext_k) == 288, "sigcontext");
_Static_assert(__builtin_offsetof(struct ucontext_k, sigmask) == 40, "ucontext");
_Static_assert(__builtin_offsetof(struct ucontext_k, mc) == 176, "ucontext");
_Static_assert(sizeof(struct fpsimd_k) == 528, "fpsimd_context");

/* no room for the frame on the program's stack: told to signal_deliver,
   which makes it a SIGSEGV; nothing of the thread's registers is changed yet */
static void no_stack(struct proc *p, int sig)
{
    if (kprintf_ratelimit())
        kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
    p->sig_frame_failed = 1;
}

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint64_t handler = a->handler;
    uint64_t restorer = a->flags & SA_RESTORER ? a->restorer : vdso_code_at(p, vdso_rt_sigreturn);
    if (!restorer) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: signal %d has a handler but no restorer, and there is no vDSO\n", p->pid, sig);
        proc_kill_self(sig);
    }
    /* the frame record, the frame below it */
    uint64_t rec = (sp - 16) & ~15UL;
    uint64_t fsp = rec - FRAME_SIZE;

    struct frame_head f;
    memset(&f, 0, sizeof f);
    siginfo_out(sig, &p->siginfo[sig], f.info);
    f.uc.ss_sp = uss->sp;
    f.uc.ss_size = uss->size;
    f.uc.ss_flags = uss->flags;
    f.uc.sigmask = back;
    int fault = tf->vector == VEC_SYNC;
    f.uc.mc.fault_address = fault ? tf->far : 0;
    memcpy(f.uc.mc.regs, tf->x, sizeof f.uc.mc.regs);
    f.uc.mc.sp = tf->sp;
    f.uc.mc.pc = tf->pc;
    f.uc.mc.pstate = tf->pstate;

    fpu_save(p->arch.fp);
    struct fpsimd_k fp = { .magic = FPSIMD_MAGIC, .size = sizeof fp, .fpsr = p->arch.fp->fpsr,
                           .fpcr = p->arch.fp->fpcr };
    memcpy(fp.v, p->arch.fp->v, sizeof fp.v);
    struct esr_k e[2] = { { ESR_MAGIC, sizeof e[0], tf->esr }, { 0, 0, 0 } };
    uint64_t record[2] = { tf->x[29], tf->x[30] };
    if (copy_to_user(fsp, &f, sizeof f) || copy_to_user(fsp + RECORDS, &fp, sizeof fp) ||
        (fault ? copy_to_user(fsp + RECORDS + sizeof fp, e, sizeof e)
               : copy_to_user(fsp + RECORDS + sizeof fp, &e[1], sizeof e[1])) ||
        copy_to_user(rec, record, sizeof record)) {
        no_stack(p, sig);
        return;
    }

    tf->x[0] = (uint64_t)sig;
    tf->x[1] = fsp;                     /* its siginfo, its ucontext */
    tf->x[2] = fsp + sizeof f.info;
    tf->x[29] = rec;
    tf->x[30] = restorer;
    tf->sp = fsp;
    tf->pc = handler;
    tf->pstate &= ~(uint64_t)(PSR_SS | 0xC00);  /* no single step, no branch type */
    tf->vector = VEC_IRQ;               /* not a system call's return any more */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return FRAME_SIZE + 16 + 16;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    uint64_t fsp = tf->sp;
    struct ucontext_k uc;
    struct fpsimd_k fp;
    int have_fp = 0;
    if ((fsp & 15) || copy_from_user(&uc, fsp + 128, sizeof uc))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    if (uc.mc.pstate & ~PSR_USER & 0xFFFFFFFF & 0x3CF)
        proc_kill_self(SIGSEGV);        /* (not EL0's, or with interrupts masked) */
    /* the records: all read before anything changes */
    for (uint64_t at = 0; at + 8 <= 4096;) {
        uint32_t r[2];
        if (copy_from_user(r, fsp + RECORDS + at, sizeof r))
            proc_kill_self(SIGSEGV);
        if (!r[0] && !r[1])
            break;
        if (r[1] < 16 || (r[1] & 15) || r[1] > 4096 - at)
            proc_kill_self(SIGSEGV);
        if (r[0] == FPSIMD_MAGIC) {
            if (r[1] != sizeof fp || have_fp || copy_from_user(&fp, fsp + RECORDS + at, sizeof fp))
                proc_kill_self(SIGSEGV);
            have_fp = 1;
        }
        at += r[1];
    }
    if (!have_fp)
        proc_kill_self(SIGSEGV);
    memcpy(tf->x, uc.mc.regs, sizeof tf->x);
    tf->sp = uc.mc.sp;
    tf->pc = uc.mc.pc;
    tf->pstate = uc.mc.pstate & PSR_USER;
    signal_set_blocked(p, uc.sigmask);
    signal_set_altstack(p, uc.ss_sp, uc.ss_size, (uint32_t)uc.ss_flags, tf->sp);   /* errors ignored */
    memcpy(p->arch.fp->v, fp.v, sizeof fp.v);
    p->arch.fp->fpsr = fp.fpsr;
    p->arch.fp->fpcr = fp.fpcr;
    fpu_restore(p->arch.fp);
    tf->vector = VEC_IRQ;
    return (long)tf->x[0];              /* entry.S stores this into x0: unchanged */
}

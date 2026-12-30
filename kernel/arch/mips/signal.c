/* Rainyday mips: a signal handler's frame, Linux's (its uapi asm/sigcontext.h,
   asm/ucontext.h): a siginfo and a ucontext with the interrupted registers
   and signal mask. struct sigaction has no restorer here: a handler returns
   into the vDSO, or, in a program without one (vdso=0), to the same two
   instructions below its frame, for which the stack must be executable. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "../../mm/vm.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "../../uaccess.h"
#include "../../vdso.h"
#include "asm/vdso.h"
#include "../common/common.h"
#include "mips.h"

struct sigcontext_k {
    uint32_t regmask, status;
    uint64_t pc, regs[32], fpregs[32];
    uint32_t acx, fpc_csr, fpc_eir, used_math, dsp;
    uint64_t mdhi, mdlo;
    uint32_t dsp_acc[6];
};

struct frame_k {
    uint32_t args[4];                   /* (the room every caller leaves) */
    uint32_t code[2];
    uint8_t info[128];
    uint32_t uc_flags, uc_link;
    uint32_t ss_sp, ss_size, ss_flags;
    struct sigcontext_k mc;
    uint32_t sigmask[4];
};
_Static_assert(__builtin_offsetof(struct frame_k, mc) == 152 + 24, "ucontext");
_Static_assert(sizeof(struct sigcontext_k) == 592, "sigcontext");
_Static_assert(__builtin_offsetof(struct frame_k, sigmask) == 152 + 24 + 592, "ucontext");

void arch_signal_frame(struct proc *p, struct trapframe *tf, int sig, const struct k_sigaction *a,
                       uint64_t sp, const struct sig_stack *uss, uint64_t back)
{
    uint32_t fsp = ((uint32_t)sp - 32 - sizeof(struct frame_k)) & ~7u;
    struct frame_k f;
    memset(&f, 0, sizeof f);
    f.code[0] = 0x24020000 | __NR_rt_sigreturn; /* li v0, ...; syscall (debuggers know a frame by these two) */
    f.code[1] = 0x0000000C;
    siginfo_out(sig, &p->siginfo[sig], f.info);
    f.ss_sp = (uint32_t)uss->sp;
    f.ss_flags = (uint32_t)uss->flags;
    f.ss_size = (uint32_t)uss->size;
    f.sigmask[0] = (uint32_t)back;
    f.sigmask[1] = (uint32_t)(back >> 32);
    f.mc.status = tf->status;
    f.mc.pc = tf->pc;
    for (int i = 1; i < 32; i++)
        f.mc.regs[i] = (uint64_t)(int64_t)(int32_t)tf->x[i];
    f.mc.mdlo = (uint64_t)(int64_t)(int32_t)tf->lo;
    f.mc.mdhi = (uint64_t)(int64_t)(int32_t)tf->hi;
    arch_thread_sync(p);
    for (int i = 0; i < 16; i++)
        f.mc.fpregs[2 * i] = p->arch.fp->d[i];
    f.mc.fpc_csr = p->arch.fp->fcsr;
    f.mc.fpc_eir = fpu_fir();
    f.mc.used_math = 1;
    if (copy_to_user(fsp, &f, sizeof f)) {
        if (kprintf_ratelimit())
            kprintf("rainyday: pid %d: no stack for signal %d\n", p->pid, sig);
        p->sig_frame_failed = 1;        /* (signal_deliver makes it a SIGSEGV) */
        return;
    }
    uint32_t code = fsp + (uint32_t)__builtin_offsetof(struct frame_k, code);
    uint64_t there = vdso_code_at(p, vdso_rt_sigreturn), pa = there ? 0 : vm_lookup(p->mm->pml4, code & ~4095u);
    if (there)
        code = (uint32_t)there;
    if (pa)
        sync_code(pa + (code & 4095), 8);       /* (8-aligned: in one page) */
    if (p->arch.fp->fcsr & 0x3F000) {    /* (an exception's cause would come again at the restore) */
        p->arch.fp->fcsr &= ~0x3F000u;
        if (fpu_there)
            fpu_restore(p->arch.fp);
    }
    tf->x[4] = (uint32_t)sig;
    tf->x[5] = a->flags & SA_SIGINFO ? fsp + (uint32_t)__builtin_offsetof(struct frame_k, info) : 0;
    tf->x[6] = fsp + (uint32_t)(__builtin_offsetof(struct frame_k, info) + sizeof f.info);
    tf->x[29] = fsp;
    tf->x[31] = code;
    tf->x[25] = (uint32_t)a->handler;
    tf->pc = (uint32_t)a->handler;
    tf->cause &= ~CAUSE_BD;
    tf->vector = EXC_INT;               /* not a system call's return any more */
}

/* the most a signal's frame takes (AT_MINSIGSTKSZ) */
uint64_t signal_frame_size(void)
{
    return sizeof(struct frame_k) + 40;
}

long sys_rt_sigreturn(struct trapframe *tf)
{
    struct proc *p = current;
    struct frame_k f;
    if ((tf->x[29] & 3) || copy_from_user(&f, tf->x[29], sizeof f))
        proc_kill_self(SIGSEGV);        /* (as Linux: a bad frame) */
    for (int i = 1; i < 32; i++)
        tf->x[i] = (uint32_t)f.mc.regs[i];
    tf->pc = (uint32_t)f.mc.pc;
    tf->lo = (uint32_t)f.mc.mdlo;
    tf->hi = (uint32_t)f.mc.mdhi;
    signal_set_blocked(p, f.sigmask[0] | (uint64_t)f.sigmask[1] << 32);
    signal_set_altstack(p, f.ss_sp, f.ss_size, f.ss_flags, tf->x[29]);  /* errors ignored */
    if (f.mc.used_math) {
        for (int i = 0; i < 16; i++)
            p->arch.fp->d[i] = f.mc.fpregs[2 * i];
        p->arch.fp->fcsr = f.mc.fpc_csr & ~0x3F000u;
        if (fpu_there)
            fpu_restore(p->arch.fp);
    }
    tf->vector = EXC_INT;               /* (its v0 and a3 are the frame's: no result) */
    return 0;
}

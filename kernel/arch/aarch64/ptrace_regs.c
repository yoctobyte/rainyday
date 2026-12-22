/* Rainyday aarch64: a stopped thread's registers as ptrace gives and takes
   them (ptrace.h): register sets only, as Linux here: user_pt_regs, the
   FP/SIMD registers, the TLS pointer, the system call's number. No
   hardware breakpoints or watchpoints (their sets: EINVAL). */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"

#define NT_ARM_TLS         0x401
#define NT_ARM_SYSTEM_CALL 0x404

#define FPSIMD_SIZE 528                 /* v[32], fpsr, fpcr, 8 bytes of nothing */

/* the step bit of the frame, and MDSCR_EL1's while it runs (thread.c) */
void arch_ptrace_step(struct proc *q, int on)
{
    q->arch.step = on;
    if (on)
        q->tf->pstate |= PSR_SS;
    else
        q->tf->pstate &= ~PSR_SS;
}

void arch_ptrace_syscall(struct trapframe *tf)
{
    (void)tf;                           /* (x0 is its first argument there) */
}

long arch_regset_size(uint64_t type)
{
    switch (type) {
    case NT_PRSTATUS:        return 34 * 8;
    case NT_PRFPREG:         return FPSIMD_SIZE;
    case NT_ARM_TLS:         return 8;
    case NT_ARM_SYSTEM_CALL: return 4;
    }
    return -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    (void)req; (void)type; (void)set;
    return 0;
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    int32_t nr = (int32_t)q->orig_nr;
    switch (type) {
    case NT_PRSTATUS:        memcpy(x, q->tf, 34 * 8); break;    /* x0..x30, sp, pc, pstate */
    case NT_PRFPREG:         memcpy(x, q->arch.fp, 520); break;
    case NT_ARM_TLS:         memcpy(x, &q->arch.tls, 8); break;
    case NT_ARM_SYSTEM_CALL: memcpy(x, &nr, 4); break;
    }
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    struct trapframe *tf = q->tf;
    int32_t nr;
    switch (type) {
    case NT_PRSTATUS: {
        uint64_t r[34];
        memcpy(r, tf, sizeof r);
        memcpy(r, x, n);
        if (r[33] & 0x3CF)              /* not EL0's, or interrupts masked */
            return -EINVAL;
        if (q->pt_kind == PTS_SYSCALL_ENTRY)
            tf->orig_x0 = r[0];         /* (the call takes its first argument there) */
        memcpy(tf, r, 33 * 8);
        tf->pstate = (r[33] & PSR_USER & ~PSR_SS) | (tf->pstate & PSR_SS);
        break;
    }
    case NT_PRFPREG:
        memcpy(q->arch.fp, x, n < 520 ? n : 520);
        break;
    case NT_ARM_TLS:
        memcpy(&q->arch.tls, x, n);
        break;
    case NT_ARM_SYSTEM_CALL:
        nr = (int32_t)q->orig_nr;
        memcpy(&nr, x, n);
        q->orig_nr = (uint64_t)(int64_t)nr;
        break;
    }
    return 0;
}

long arch_peekuser(struct proc *q, uint64_t off, uint64_t *v) { (void)q; (void)off; (void)v; return -EIO; }
long arch_pokeuser(struct proc *q, uint64_t off, uint64_t v) { (void)q; (void)off; (void)v; return -EIO; }

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    (void)q; (void)req; (void)addr; (void)data; (void)v; (void)at;
    return -EIO;
}

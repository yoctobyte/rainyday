/* Rainyday riscv64: a stopped thread's registers as ptrace gives and takes
   them (ptrace.h): register sets only, as Linux here: user_regs_struct and
   the D state. There is no single step in the architecture (Linux too
   answers EIO): a debugger places breakpoints. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"

#define NT_RISCV_VECTOR 0x900           /* struct vstate */
#define FP_SIZE 264                     /* f[32], fcsr, 4 bytes of nothing */

void arch_ptrace_step(struct proc *q, int on) { (void)q; (void)on; }

/* (as Linux: a0 is its result by now, ENOSYS until it has one; its first
   argument is out of a tracer's reach) */
void arch_ptrace_syscall(struct trapframe *tf) { tf_set_ret(tf, (uint64_t)-ENOSYS); }

long arch_regset_size(uint64_t type)
{
    return type == NT_PRSTATUS ? 32 * REGBYTES : type == NT_PRFPREG ? FP_SIZE :
           type == NT_RISCV_VECTOR && vlenb ? (long)VSTATE_SIZE : -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    (void)req; (void)type; (void)set;
    return 0;
}

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    if (type == NT_PRSTATUS)
        memcpy(x, q->tf->x, 32 * REGBYTES);
    else if (type == NT_PRFPREG)
        memcpy(x, q->arch.fp, FP_SIZE);
    else if (type == NT_RISCV_VECTOR && (q->tf->status & SR_VS))
        memcpy(x, q->arch.v, VSTATE_SIZE);      /* (else none used yet: zeros) */
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    if (type == NT_PRSTATUS) {
        memcpy(q->tf->x, x, n);
        if (q->pt_kind == PTS_SYSCALL_ENTRY)
            q->orig_nr = (uint64_t)(int64_t)(int32_t)q->tf->x[17];
    } else if (type == NT_PRFPREG) {
        memcpy(q->arch.fp, x, n < 260 ? n : 260);
    } else if (type == NT_RISCV_VECTOR) {
        const struct vstate *v = (const struct vstate *)x;
        if (n >= sizeof *v && v->vlenb != vlenb)
            return -EINVAL;
        if (!(q->tf->status & SR_VS))
            memset(q->arch.v, 0, VSTATE_SIZE);
        memcpy(q->arch.v, x, n);
        q->arch.v->vlenb = vlenb;
        q->tf->status = (q->tf->status & ~(reg_t)SR_VS) | SR_VS_CLEAN;       /* (loaded when it runs) */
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

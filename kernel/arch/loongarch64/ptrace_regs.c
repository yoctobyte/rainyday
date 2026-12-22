/* Rainyday loongarch64: a stopped thread's registers as ptrace gives and takes
   them (ptrace.h): register sets only, as Linux here: user_pt_regs (the
   frame's first words), the floating-point and the vector registers. No
   single step yet: PTRACE_SINGLESTEP is EIO. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../ptrace.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "loongarch.h"

#define NT_LOONGARCH_LSX  0xa02
#define NT_LOONGARCH_LASX 0xa03
#define REGS 35                         /* words of user_pt_regs in use: r0..r31, orig_a0, ERA, BADV; 45 in all */

void arch_ptrace_step(struct proc *q, int on) { (void)q; (void)on; }
void arch_ptrace_syscall(struct trapframe *tf) { tf_set_ret(tf, (uint64_t)-ENOSYS); }

long arch_regset_size(uint64_t type)
{
    return type == NT_PRSTATUS ? 45 * 8 : type == NT_PRFPREG ? 34 * 8 :
           type == NT_LOONGARCH_LSX && cpu_vectors >= 2 ? 32 * 16 :
           type == NT_LOONGARCH_LASX && cpu_vectors >= 3 ? 32 * 32 : -EINVAL;
}

int arch_ptrace_old(long req, uint64_t *type, int *set)
{
    (void)req; (void)type; (void)set;
    return 0;
}

static uint32_t words(uint64_t type) { return type == NT_LOONGARCH_LASX ? 4 : type == NT_LOONGARCH_LSX ? 2 : 1; }

void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x)
{
    if (type == NT_PRSTATUS) {
        memcpy(x, q->tf, REGS * 8);
        return;
    }
    const struct fpstate *f = q->arch.fp;
    uint32_t w = words(type);
    for (uint32_t i = 0; i < 32; i++)
        memcpy(x + i * w * 8, f->r[i], w * 8);
    if (type == NT_PRFPREG) {
        memcpy(x + 256, f->fcc, 8);
        memcpy(x + 264, &f->fcsr, 4);
    }
}

long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n)
{
    if (type == NT_PRSTATUS) {
        memcpy(q->tf, x, n < REGS * 8 ? n : REGS * 8);
        q->tf->x[0] = 0;
        if (q->pt_kind == PTS_SYSCALL_ENTRY)
            q->orig_nr = (uint64_t)(int64_t)(int32_t)q->tf->x[11];
        return 0;
    }
    struct fpstate *f = q->arch.fp;
    uint32_t w = words(type), level = type == NT_LOONGARCH_LASX ? 3 : type == NT_LOONGARCH_LSX ? 2 : 1;
    for (uint32_t i = 0; i < 32 && (i + 1) * w * 8 <= n; i++)
        memcpy(f->r[i], x + i * w * 8, w * 8);
    if (type == NT_PRFPREG && n >= 264)
        memcpy(f->fcc, x + 256, 8);
    if (type == NT_PRFPREG && n >= 268)
        memcpy(&f->fcsr, x + 264, 4);
    if (level > f->level)
        f->level = level;               /* (loaded when it runs) */
    return 0;
}

long arch_peekuser(struct proc *q, uint64_t off, uint64_t *v) { (void)q; (void)off; (void)v; return -EIO; }
long arch_pokeuser(struct proc *q, uint64_t off, uint64_t v) { (void)q; (void)off; (void)v; return -EIO; }

long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at)
{
    (void)q; (void)req; (void)addr; (void)data; (void)v; (void)at;
    return -EIO;
}

/* Rainyday riscv64: a thread's state besides its registers: the F and D
   registers and the vector ones (in its kernel-stack block). The vector state
   is the CPU's, newer than p->arch.v, while the frame's sstatus.VS says
   dirty; off: the program has used none since it started. The TLS pointer is tp, x4 of the
   frame. And the calls only this arch has. */
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "asm/thread.h"
#include "asm/trap.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "riscv.h"

static const struct fpstate clean;      /* all zeros: round to nearest */

uint64_t arch_thread_extra(void)
{
    return sizeof(struct fpstate) + 16 + (vlenb ? VSTATE_SIZE : 0);     /* the areas and their alignment */
}

static void keep_vectors(struct proc *p)
{
    if (!p->tf || (p->tf->status & SR_VS) != SR_VS)
        return;
    csr_set(sstatus, SR_VS);            /* (till the way out loads the frame's) */
    vector_save(p->arch.v);
    p->tf->status = (p->tf->status & ~(uint64_t)SR_VS) | SR_VS_CLEAN;
}

/* p's vector state, as p->arch.v has it, into the CPU: on from here */
void vector_load(struct proc *p)
{
    csr_set(sstatus, SR_VS);
    vector_restore(p->arch.v);
    p->tf->status = (p->tf->status & ~(uint64_t)SR_VS) | SR_VS_CLEAN;
}

/* An illegal instruction of p's: with the vectors off it may be its first
   vector one, which runs again with them on, all zeros */
int vector_first_use(struct proc *p, struct trapframe *tf)
{
    uint16_t half[2];
    if (!vlenb || (tf->status & SR_VS) || copy_from_user(&half[0], tf_pc(tf), 2) || (half[0] & 3) != 3 ||
        copy_from_user(&half[1], tf_pc(tf) + 2, 2))
        return 0;
    uint32_t in = half[0] | (uint32_t)half[1] << 16, op = in & 0x7F, width = in >> 12 & 7, csr = in >> 20;
    if (!(op == 0x57 ||                                                 /* OP-V */
          ((op == 0x07 || op == 0x27) && (width == 0 || width >= 5)) || /* vector loads and stores */
          (op == 0x73 && (width & 3) && ((csr >= 0x008 && csr <= 0x00F) || (csr >= 0xC20 && csr <= 0xC22)))))
        return 0;
    memset(p->arch.v, 0, VSTATE_SIZE);
    p->arch.v->vlenb = vlenb;
    vector_load(p);
    return 1;
}

void arch_thread_init(struct proc *p, uint8_t *block)
{
    p->arch.fp = (struct fpstate *)(((uint64_t)block + 15) & ~15UL);
    *p->arch.fp = clean;
    p->arch.v = vlenb ? (struct vstate *)(p->arch.fp + 1) : 0;
}

void arch_switch_in(struct proc *p)
{
    fpu_restore(p->arch.fp);
    if (p->tf && (p->tf->status & SR_VS))
        vector_load(p);
}

void arch_switch_out(struct proc *p)
{
    fpu_save(p->arch.fp);
    keep_vectors(p);
}

void arch_thread_fork(struct proc *c, struct proc *p, int settls, uint64_t tls)
{
    fpu_save(p->arch.fp);
    *c->arch.fp = *p->arch.fp;
    if (c->tf->status & SR_VS) {        /* (its copy of the frame) */
        keep_vectors(p);
        memcpy(c->arch.v, p->arch.v, VSTATE_SIZE);
        c->tf->status = (c->tf->status & ~(uint64_t)SR_VS) | SR_VS_CLEAN;
    }
    if (settls)
        c->tf->x[4] = tls;
}

void arch_thread_exec(struct proc *p)
{
    *p->arch.fp = clean;
    fpu_restore(&clean);
    p->tf->status &= ~(uint64_t)SR_VS;
}

void arch_thread_sync(struct proc *p)
{
    fpu_save(p->arch.fp);
    keep_vectors(p);
}

/* below tf: swtch's saved ra, s0..s11 */
uint64_t arch_initial_ctx(struct trapframe *tf)
{
    uint64_t *sp = (uint64_t *)tf - 14;
    tf->status = 0;                     /* (no vectors: arch_switch_in looks before a process the kernel starts has a frame) */
    memset(sp, 0, 14 * 8);
    sp[0] = (uint64_t)fork_trampoline;
    return (uint64_t)sp;
}

#define NR_riscv_hwprobe      258
#define NR_riscv_flush_icache 259

long arch_dispatch(struct trapframe *tf)
{
    if (tf->x[17] == NR_riscv_flush_icache) {   /* (start, end, flags: 1, this thread alone) */
        if (tf_arg(tf, 2) & ~1UL)
            return -EINVAL;
        sync_code(0, 0);
        return 0;
    }
    if (tf->x[17] == NR_riscv_hwprobe)
        return sys_hwprobe(tf);
    return -ENOSYS;
}

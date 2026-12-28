/* Rainyday armv6: as arm's, but the unit may have left an instruction to
   software (vfp11.c): done before anything looks at the registers, dropped
   when they get others. */
#ifndef RAINYDAY_ASM_FPU_ARMV6_H
#define RAINYDAY_ASM_FPU_ARMV6_H
#define ARCH_FPU_UNFINISHED
#include "../../../arm/include/asm/fpu.h"

struct trapframe;
void vfp11_settle(void);
void vfp11_drop(void);
int vfp11_trap(struct trapframe *tf);

static inline void fpu_save(struct fpstate *area)
{
    vfp11_settle();
    fpu_save_regs(area);
}
static inline void fpu_restore(const struct fpstate *area)
{
    vfp11_drop();
    fpu_restore_regs(area);
}
static inline int fpu_trap(struct trapframe *tf) { return vfp11_trap(tf); }     /* an undefined instruction: 1, it was that */
#endif

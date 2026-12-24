/* Rainyday mips: the floating-point registers of a process (entry.S): 16 of 64
   bits (Status.FR = 0, as the 32-bit ABI has them) and FCSR. */
#ifndef RAINYDAY_ASM_FPU_H
#define RAINYDAY_ASM_FPU_H
#include <stdint.h>

struct fpstate {
    uint64_t d[16];                     /* $f0, $f2, ... $f30 */
    uint32_t fcsr, pad;
} __attribute__((aligned(8)));

void fpu_save(struct fpstate *area);    /* (nothing without an FPU: thread.c asks) */
void fpu_restore(const struct fpstate *area);
#endif

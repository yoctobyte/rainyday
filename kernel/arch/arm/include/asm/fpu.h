/* Rainyday arm: the VFP and NEON registers of a process (fpu.S): D0-D31
   (D16-D31 zeros on a CPU without them) and FPSCR. */
#ifndef RAINYDAY_ASM_FPU_H
#define RAINYDAY_ASM_FPU_H
#include <stdint.h>

struct fpstate {
    uint64_t d[32];
    uint32_t fpscr, pad;
} __attribute__((aligned(8)));

extern uint32_t fpu_d32;                /* the CPU has D16-D31 (cpu.c) */
void fpu_save(struct fpstate *area);
void fpu_restore(const struct fpstate *area);
#endif

/* Rainyday loongarch64: the floating-point and vector registers of a process
   (fpu.S): f0..f31 are the low 64 bits of the vectors, 128 bits (LSX) or 256
   (LASX). A program starts with f alone; its first LSX or LASX instruction
   turns those on for it (thread.c, vector_first_use). */
#ifndef RAINYDAY_ASM_FPU_H
#define RAINYDAY_ASM_FPU_H
#define FP_FCC   1024                   /* offsets, for fpu.S */
#define FP_FCSR  1032
#ifndef __ASSEMBLER__
#include <stdint.h>

struct fpstate {
    uint64_t r[32][4];
    uint8_t fcc[8];
    uint32_t fcsr;
    uint32_t level;                     /* 1 f, 2 LSX, 3 LASX: how much of r is in use */
} __attribute__((aligned(32)));
_Static_assert(__builtin_offsetof(struct fpstate, fcsr) == FP_FCSR, "fpu.S");

void fpu_save(struct fpstate *area, int level);
void fpu_restore(const struct fpstate *area, int level);
#endif
#endif

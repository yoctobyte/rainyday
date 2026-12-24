/* Rainyday s390x: the floating-point and vector registers of a process
   (fpu.S): f0..f15 are the high halves of v0..v15; without the vector
   facility there are only those. */
#ifndef RAINYDAY_ASM_FPU_H
#define RAINYDAY_ASM_FPU_H
#define FP_FPC   512                    /* offset, for fpu.S */
#ifndef __ASSEMBLER__
#include <stdint.h>

struct fpstate {
    uint64_t v[32][2];
    uint32_t fpc, pad;
} __attribute__((aligned(16)));
_Static_assert(__builtin_offsetof(struct fpstate, fpc) == FP_FPC, "fpu.S");

extern int cpu_vectors;                 /* cpuinfo.c */
void fpu_save(struct fpstate *area, int vectors);
void fpu_restore(const struct fpstate *area, int vectors);
#endif
#endif

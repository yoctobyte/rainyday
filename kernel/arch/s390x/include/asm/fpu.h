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

/* a control word as a program gives it (a signal's frame, ptrace), made one
   the CPU loads: a reserved bit or rounding mode (4 to 6) would be
   the kernel's exception */
static inline uint32_t fpc_clean(uint32_t fpc)
{
    fpc &= 0xF8F8FF77;
    return (fpc & 7) >= 4 && (fpc & 7) <= 6 ? fpc & ~7u : fpc;
}
#endif
#endif

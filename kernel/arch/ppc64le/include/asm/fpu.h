/* Rainyday ppc64le: the floating-point and vector registers of a process: the
   64 VSRs (f0..f31 are the first halves of the first 32, v0..v31 the other
   32), always on for a program, and the few special registers it may use. */
#ifndef RAINYDAY_ASM_FPU_H
#define RAINYDAY_ASM_FPU_H
#define FP_FPSCR  1024                  /* offsets, for fpu.S */
#define FP_VSCR   1040
#define FP_VRSAVE 1056
#define FP_TAR    1064
#define FP_DSCR   1072
#ifndef __ASSEMBLER__
#include <stdint.h>

struct fpstate {
    uint64_t vsr[64][2];                /* [1]: doubleword 0 (f's), as a little-endian store has it */
    uint64_t fpscr, pad;
    uint32_t vscr[4];                   /* the register is the first word */
    uint64_t vrsave, tar, dscr, pad2;
} __attribute__((aligned(16)));
_Static_assert(__builtin_offsetof(struct fpstate, dscr) == FP_DSCR, "fpu.S");

void fpu_save(struct fpstate *area);
void fpu_restore(const struct fpstate *area);
#endif
#endif

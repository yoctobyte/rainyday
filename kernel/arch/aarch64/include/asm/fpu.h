/* Rainyday aarch64: the FP and SIMD registers of a process (fpu.S): V0-V31,
   FPSR, FPCR. SVE and SME are not offered (a program that uses them gets
   SIGILL). */
#ifndef RAINYDAY_ASM_FPU_H
#define RAINYDAY_ASM_FPU_H
#include <stdint.h>

struct fpstate {
    uint64_t v[64];                     /* V0..V31, low half first */
    uint32_t fpsr, fpcr;
    uint64_t pad;
} __attribute__((aligned(16)));

void fpu_save(struct fpstate *area);
void fpu_restore(const struct fpstate *area);
#endif

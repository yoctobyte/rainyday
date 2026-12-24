/* Rainyday arm: what arch/common/vdso32.c needs of the CPU (in the vDSO, so
   in user mode; all of it inline or in its section) */
#define DIV64 VDSO_FN
#include "../../div64.h"

INL uint32_t div64by(uint64_t n, uint32_t v, uint32_t *rem)
{
    return div64((uint32_t)(n >> 32), (uint32_t)n, v, rem);
}

INL uint32_t vdso_here(void)
{
    uint32_t pc;
    __asm__ ("mov %0, pc" : "=r"(pc));
    return pc;
}

INL void vdso_pause(void) { __asm__ volatile ("yield"); }
INL void vdso_rmb(void) { __asm__ volatile ("dmb ish" : : : "memory"); }

INL uint64_t vdso_counter(const volatile struct vvar *v)
{
    uint32_t lo, hi;
    (void)v;
    __asm__ volatile ("isb\n\tmrrc p15, 1, %0, %1, c14" : "=r"(lo), "=r"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}

INL long vdso_call2(uint32_t nr, uint32_t a, uint32_t b)
{
    register uint32_t r0 __asm__("r0") = a, r1 __asm__("r1") = b, r7 __asm__("r7") = nr;
    __asm__ volatile ("svc #0" : "+r"(r0) : "r"(r1), "r"(r7) : "memory");
    return (long)r0;
}

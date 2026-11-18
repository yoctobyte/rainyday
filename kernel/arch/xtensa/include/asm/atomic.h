/* Rainyday Xtensa: atomic operations the portable code uses. The ESP32-S3's
   LX7 cores have S32C1I: compare with SCOMPARE1, store if equal, always
   return what memory held (internal SRAM only, where the kernel's data
   lives). */
#ifndef RAINYDAY_ASM_ATOMIC_H
#define RAINYDAY_ASM_ATOMIC_H

#include <stdint.h>

/* *p = nv if it is old, atomically against every CPU; returns what *p was */
static inline uint32_t cmpxchg32(volatile uint32_t *p, uint32_t old, uint32_t nv)
{
    __asm__ volatile ("wsr.scompare1 %1\n\ts32c1i %0, %2, 0"
                      : "+a"(nv) : "a"(old), "a"(p) : "memory");
    return nv;
}

#endif

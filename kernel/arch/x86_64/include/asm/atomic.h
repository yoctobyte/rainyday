/* Rainyday x86-64: atomic operations the portable code uses. */
#ifndef RAINYDAY_ASM_ATOMIC_H
#define RAINYDAY_ASM_ATOMIC_H

#include <stdint.h>

/* *p = nv if it is old, atomically against every CPU; returns what *p was */
static inline uint32_t cmpxchg32(volatile uint32_t *p, uint32_t old, uint32_t nv)
{
    uint32_t prev;
    __asm__ volatile ("lock cmpxchgl %2, (%1)" : "=a"(prev) : "r"(p), "r"(nv), "0"(old) : "memory");
    return prev;
}

#endif

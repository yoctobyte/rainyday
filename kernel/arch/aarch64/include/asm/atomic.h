/* Rainyday aarch64: atomic operations the portable code uses. */
#ifndef RAINYDAY_ASM_ATOMIC_H
#define RAINYDAY_ASM_ATOMIC_H

#include <stdint.h>

/* *p = nv if it is old, atomically against every CPU; returns what *p was */
static inline uint32_t cmpxchg32(volatile uint32_t *p, uint32_t old, uint32_t nv)
{
    __atomic_compare_exchange_n(p, &old, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return old;
}

#endif

/* Rainyday Xtensa: the clock the portable code reads (clock.c). */
#ifndef RAINYDAY_ASM_CLOCK_H
#define RAINYDAY_ASM_CLOCK_H

#include <stdint.h>

uint64_t clock_ns(void);        /* nanoseconds since boot */
int clock_fine(void);           /* 1: to the counter's resolution; 0: to the tick's */
uint64_t cycles(void);          /* the cycle counter (CCOUNT), widened to 64 bits */

#endif

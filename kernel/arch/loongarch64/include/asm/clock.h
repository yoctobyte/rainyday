/* Rainyday loongarch64: the clock the portable code reads (the stable counter; the
   tick over it: arch/common/timer.c) */
#ifndef RAINYDAY_ASM_CLOCK_H
#define RAINYDAY_ASM_CLOCK_H

#include <stdint.h>

uint64_t clock_ns(void);        /* nanoseconds since boot */
int clock_fine(void);           /* 1: to the counter's resolution; 0: to the tick's */
uint64_t cycles(void);          /* the counter, as it is */
int clock_base(uint64_t *base, uint64_t *hz);  /* clock_ns()'s counter at 0 and its rate (vdso.c) */

#endif

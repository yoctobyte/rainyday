/* Rainyday x86-64: the clock the portable code reads (tsc.c). */
#ifndef RAINYDAY_ASM_CLOCK_H
#define RAINYDAY_ASM_CLOCK_H

#include <stdint.h>

uint64_t clock_ns(void);        /* nanoseconds since boot */
int clock_fine(void);           /* 1: to the counter's resolution; 0: to the tick's */
uint64_t cycles(void);          /* the cycle counter, as it is */
int clock_base(uint64_t *base, uint64_t *hz);  /* clock_ns()'s counter at 0 and its rate; 0: ticks only (vdso.c) */

/* a virtual machine's stolen time: how long CPU cpu was ready to run and
   the host ran something else, in ns, as KVM counts it (0: not told) */
#define ARCH_STEAL_NS 1
uint64_t arch_steal_ns(int cpu);

#endif

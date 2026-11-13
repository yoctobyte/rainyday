/* Gibux x86-64: the time-stamp counter, the clock's fine part. */
#ifndef GIBUX_ARCH_X86_64_TSC_H
#define GIBUX_ARCH_X86_64_TSC_H

#include <stdint.h>

void tsc_init(void);            /* measure its rate (before interrupts) */
uint64_t clock_ns(void);        /* nanoseconds since boot */
int clock_fine(void);           /* 1: to the counter's resolution; 0: to the tick's */

#endif

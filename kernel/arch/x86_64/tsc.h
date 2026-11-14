/* Gibux x86-64: the time-stamp counter, the clock's fine part. */
#ifndef GIBUX_ARCH_X86_64_TSC_H
#define GIBUX_ARCH_X86_64_TSC_H

#include <stdint.h>

void tsc_init(void);            /* measure its rate (before interrupts) */
uint64_t clock_ns(void);        /* nanoseconds since boot */
int clock_fine(void);
uint64_t tsc_rate(void);        /* its rate in Hz; 0: not measured */           /* 1: to the counter's resolution; 0: to the tick's */
uint64_t cycles(void);
uint64_t kvm_wall_epoch(void);  /* KVM's time of day (s since 1970); 0: none */          /* the cycle counter, as it is */

#endif

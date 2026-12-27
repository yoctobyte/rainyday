/* Rainyday x86-64: the time-stamp counter, the clock's fine part. */
#ifndef RAINYDAY_ARCH_X86_64_TSC_H
#define RAINYDAY_ARCH_X86_64_TSC_H

#include <stdint.h>
#include "asm/clock.h"

void tsc_init(void);            /* measure its rate (before interrupts) */
uint64_t tsc_rate(void);        /* its rate in Hz; 0: not measured */
uint64_t kvm_wall_epoch(void);  /* KVM's time of day (s since 1970); 0: none */

void steal_init(int cpu);        /* on CPU cpu, and after a reset of it: its stolen time told from here on */
void tsc_resume(uint64_t ns);           /* after S3: the clock goes on from ns */
#endif

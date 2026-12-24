/* Rainyday s390x: the TOD clock, which all CPUs read alike: 4096 a microsecond
   since 1900, and each CPU's clock comparator, which interrupts from a value
   of it on. The tick over them is arch/common/timer.c. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "asm/rtc.h"
#include "asm/trap.h"
#include "s390.h"

uint64_t cycles(void)
{
    uint64_t t;
    __asm__ volatile ("stckf %0" : "=Q"(t) : : "cc", "memory");
    return t;
}

void arch_init_clock(void)
{
    clock_start(4096000000UL, "the TOD clock");
}

void timer_set(uint64_t at)
{
    __asm__ volatile ("sckc %0" : : "Q"(at));
}

void timer_cpu_setup(void)
{
    timer_set(~0UL);                    /* (its interruption is let in from the start: boot_crs) */
}

int64_t rtc_fw_get(void)
{
    return (int64_t)(cycles() / 4096000000UL) - 2208988800; /* (from 1900 to 1970) */
}

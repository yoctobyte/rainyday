/* Rainyday ppc64le: the time base, which all CPUs read alike, at the rate
   the device tree gives, and each CPU's decrementer, which counts down at the
   same rate and interrupts below 0. The tick over them is arch/common/timer.c. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "ppc64.h"

uint64_t cycles(void)
{
    uint64_t t;
    __asm__ volatile ("isync\n\tmftb %0" : "=r"(t) : : "memory");
    return t;
}

void arch_init_clock(void)
{
    uint32_t hz = 0;
    int l;
    for (int n = fdt_next(0); n >= 0 && !hz; n = fdt_next(n)) {
        const char *type = fdt_prop(n, "device_type", &l);
        if (type && strcmp(type, "cpu") == 0)
            hz = fdt_u32(n, "timebase-frequency", 0);
    }
    clock_start(hz, "the time base");
}

void timer_set(uint64_t at)
{
    uint64_t now = cycles(), left = at > now ? at - now : 1;
    spr_write(SPR_DEC, left > 0x7FFFFFFF ? 0x7FFFFFFF : left);
}

void timer_cpu_setup(void)
{
}

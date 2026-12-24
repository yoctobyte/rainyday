/* Rainyday mips: Count, which runs at a fixed rate (mostly half the CPU's), 32
   bits counted on here to 64, and Compare, which interrupts when Count
   reaches it. The tick over it is arch/common/timer.c. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "asm/smp.h"
#include "../../lib/fdt.h"
#include "../common/common.h"
#include "mips.h"

uint32_t malta_count_hz(void);

/* (looked at far more often than it wraps: every tick; interrupts masked.
   smp.c sees to it that the CPUs' are alike) */
static uint64_t seen[MAXCPU];

uint64_t cycles(void)
{
    uint64_t *s = &seen[cpu_index()];
    return *s += (uint32_t)(read_c0(9, 0) - (uint32_t)*s);
}

void cycles_from(uint64_t v) { seen[cpu_index()] = v; }

uint64_t boot_noise(void) { return (uint64_t)read_c0(1, 0) << 32 | read_c0(9, 0); }

int arch_random_word(uint64_t *v)       /* (none in the CPU) */
{
    (void)v;
    return 0;
}

void arch_init_clock(void)
{
    uint32_t said = fdt_u32(fdt_path("/cpus"), "mips-hpt-frequency", 0);
    clock_start(said ? said : malta_count_hz(), "the CPU's counter");
}

/* (it fires when Count passes the value, so one it has passed is set again, later) */
void timer_set(uint64_t at)
{
    for (uint32_t more = 64; ; more *= 2) {
        write_c0((uint32_t)at, 11, 0);
        if ((int64_t)(cycles() - at) < 0)
            return;
        at = cycles() + more;
    }
}

void timer_cpu_setup(void)
{
    write_c0(read_c0(9, 0) - 1, 11, 0);
    gic_cpu_setup();
    write_c0(read_c0(12, 0) | ST_IM_TIMER, 12, 0);
}

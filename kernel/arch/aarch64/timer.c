/* Rainyday aarch64: the generic timer. The virtual counter (CNTVCT_EL0) is
   the clock, at the rate CNTFRQ_EL0 says; the virtual timer of each CPU is
   its tick, set each time for the next tick's boundary or the earliest
   fine deadline (proc.c's hr_next), whichever comes first. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/smp.h"
#include "asm/setup.h"
#include "../../proc.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "arm64.h"

static uint64_t base, hz;

uint64_t cycles(void)
{
    isb();                              /* (not read ahead of what came before) */
    return read_sysreg(cntvct_el0);
}

void arch_init_clock(void)
{
    hz = read_sysreg(cntfrq_el0);
    int t = fdt_find(0, "arm,armv8-timer");
    uint32_t said = fdt_u32(t, "clock-frequency", 0);  /* (firmware that left CNTFRQ unset) */
    if (said)
        hz = said;
    if (!hz)
        panic("the timer's rate is not known (CNTFRQ_EL0 is 0)");
    base = cycles() - ticks * (hz / HZ);
    kprintf("rainyday: clock: the generic timer, %llu.%02llu MHz\n", (unsigned long long)hz / 1000000,
            (unsigned long long)hz / 10000 % 100);
}

uint64_t clock_ns(void)
{
    if (!hz)
        return 0;
    uint64_t d = cycles() - base;
    return d / hz * 1000000000 + d % hz * 1000000000 / hz;      /* (hz < 2^34: no overflow) */
}

int clock_fine(void)
{
    return hz != 0;
}

int clock_base(uint64_t *b, uint64_t *h)
{
    *b = base;
    *h = hz;
    return hz != 0;
}

/* ---- each CPU's timer ---- */

#define MIN_ARM_NS 4000                 /* (sooner: no faster than an interrupt's own cost) */
static uint64_t armed_at[MAXCPU];       /* each CPU's next interrupt, clock_ns */
static int irq = -1;

static void arm(uint64_t want)
{
    uint64_t now = clock_ns(), tick = 1000000000ULL / HZ;
    uint64_t at = (now / tick + 1) * tick;
    if (want < at)
        at = want;
    if (at < now + MIN_ARM_NS)
        at = now + MIN_ARM_NS;
    armed_at[cpu_index()] = at;
    /* (rounded up: an interrupt before the boundary would find no tick) */
    write_sysreg(base + at / 1000000000 * hz + (at % 1000000000 * hz + 999999999) / 1000000000, cntv_cval_el0);
    write_sysreg(1, cntv_ctl_el0);      /* on, not masked */
    isb();
}

void arch_timer_rearm(void)
{
    arm(hr_next());
}

void arch_timer_soon(uint64_t ns)
{
    if (irq >= 0 && ns < armed_at[cpu_index()])
        arm(ns);
}

static void timer_irq(int user)
{
    timer_tick(user);
    arch_timer_rearm();                 /* (its line drops with the new deadline) */
}

void timer_cpu_init(void)
{
    if (irq < 0) {
        /* the tree's interrupts: secure, non-secure, virtual, hypervisor */
        int level;
        irq = fdt_irq(fdt_find(0, "arm,armv8-timer"), 2, &level);
        if (irq < 0)
            irq = 27;                   /* (PPI 11, what the base architecture recommends) */
        irq_percpu(irq, timer_irq);
    }
    irq_percpu_on(irq);
    arm(~0ULL);
}

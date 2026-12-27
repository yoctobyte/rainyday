/* Rainyday: the clock and the tick over a counter of a fixed rate that every
   CPU reads alike (the arch's cycles()) and a timer per CPU that fires when
   it reaches a value (timer_set): set each time for the next tick's boundary
   or the earliest fine deadline (proc.c's hr_next), whichever comes first. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/smp.h"
#include "../../proc.h"
#include "../../panic.h"
#include "../../vdso.h"
#include "../../kprintf.h"
#include "common.h"

static uint64_t base, hz;

void clock_start(uint64_t rate, const char *what)
{
    if (!rate)
        panic("the clock's rate is not known");
    hz = rate;
    base = cycles() - ticks * (hz / HZ);
    kprintf("rainyday: clock: %s, %llu.%02llu MHz\n", what, (unsigned long long)hz / 1000000,
            (unsigned long long)hz / 10000 % 100);
}

uint64_t clock_ns(void)
{
    if (!hz)
        return 0;
    uint64_t d = cycles() - base;
    return d / hz * 1000000000 + d % hz * 1000000000 / hz;      /* (hz < 2^34: no overflow) */
}

/* the machine was off: on from where the clock stood, wherever the counter
   is now (some go on meanwhile: s390x's; pm_hibernate adds the time it was
   off to the wall clock) */
void clock_resume(uint64_t ns)
{
    base = cycles() - (ns / 1000000000 * hz + ns % 1000000000 * hz / 1000000000);
    vdso_update();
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
static int runs;                        /* some CPU's timer does */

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
    timer_set(base + at / 1000000000 * hz + (at % 1000000000 * hz + 999999999) / 1000000000);
}

void arch_timer_rearm(void)
{
    arm(hr_next());
}

void arch_timer_soon(uint64_t ns)
{
    if (runs && ns < armed_at[cpu_index()])
        arm(ns);
}

void timer_irq(int user)
{
    timer_tick(user);
    arch_timer_rearm();                 /* (its interrupt goes with the new deadline) */
}

void timer_cpu_init(void)
{
    timer_cpu_setup();
    runs = 1;
    arm(~0ULL);
}

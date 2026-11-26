/* Rainyday Xtensa (ESP32-S3): the clocks. Time is the system timer's unit 0:
   a 52-bit counter at 16 MHz that runs from reset. The tick is the CPU's
   own timer (CCOMPARE0, interrupt 6, level 1). */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/io.h"
#include "../../proc.h"

#define SYSTIMER        0x60023000u
#define UNIT0_OP        (SYSTIMER + 0x04)
#define UNIT0_VALUE_HI  (SYSTIMER + 0x40)
#define UNIT0_VALUE_LO  (SYSTIMER + 0x44)
#define OP_UPDATE       (1u << 30)
#define OP_VALID        (1u << 29)
#define SYSTIMER_HZ     16000000u

#define CPU_HZ          80000000u       /* (the bootloader's setting) */
#define TIMER_INT       6

static uint64_t systimer(void)
{
    writel(OP_UPDATE, REG(UNIT0_OP));
    while (!(readl(REG(UNIT0_OP)) & OP_VALID))
        ;
    uint32_t hi = readl(REG(UNIT0_VALUE_HI)), lo = readl(REG(UNIT0_VALUE_LO));
    return ((uint64_t)hi << 32) | lo;
}

/* the count time starts from: set by the first look, which may come
   before clock_init (a timestamp, the kernel lock's tick catch-up): the
   counter has run since reset, the bootloader's time in it, and ticks
   counted from there would stay ahead of a clock started again from 0,
   the first sleep after boot waiting the difference out (0014) */
static uint64_t boot_count;

uint64_t clock_ns(void)
{
    if (!boot_count)
        boot_count = systimer();
    uint64_t t = systimer() - boot_count;
    return t / 16 * 1000 + t % 16 * 1000 / 16;     /* 62.5 ns a count */
}

int clock_fine(void)
{
    return 1;
}

uint64_t cycles(void)
{
    uint32_t c;
    __asm__ volatile ("rsr.ccount %0" : "=a"(c));
    return c;
}

static void ccompare_next(void)
{
    uint32_t c;
    __asm__ volatile ("rsr.ccount %0" : "=a"(c));
    c += CPU_HZ / HZ;
    __asm__ volatile ("wsr.ccompare0 %0\n\tisync" : : "a"(c));
}

void clock_init(void)
{
    if (!boot_count)
        boot_count = systimer();
}

/* the tick: start it (the interrupt unmasked by irq.c) */
void tick_start(void)
{
    ccompare_next();
}

void tick_interrupt(void)
{
    ccompare_next();                    /* (writing CCOMPARE0 also clears the interrupt) */
}

int tick_line(void)
{
    return TIMER_INT;
}

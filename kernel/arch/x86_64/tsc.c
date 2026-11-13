/* Gibux x86-64: the time-stamp counter as the clock's fine part. Its rate
   is measured once at boot against the 8254's channel 2 (50 ms, as Linux's
   pit_calibrate_tsc does); after that clock_ns() is nanoseconds since boot
   to the counter's resolution, where the timer tick alone gives 10 ms. */
#include <stdint.h>
#include "io.h"
#include "tsc.h"
#include "../../proc.h"
#include "../../kprintf.h"

#define PIT_CH2   0x42
#define PIT_CMD   0x43
#define PIT_GATE  0x61
#define PIT_HZ    1193182

static uint64_t tsc_hz;         /* 0: not measured; the tick count stands in */
static uint64_t tsc_base;       /* the counter at boot (when measured) */

static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/* one measurement: counter ticks in 1/20 s; 0 if the PIT did not count */
static uint64_t measure(void)
{
    uint32_t latch = PIT_HZ / 20;
    /* gate on, speaker off; channel 2, lobyte/hibyte, mode 0 (count down once) */
    outb(PIT_GATE, (uint8_t)((inb(PIT_GATE) & ~0x02) | 0x01));
    outb(PIT_CMD, 0xB0);
    outb(PIT_CH2, (uint8_t)latch);
    outb(PIT_CH2, (uint8_t)(latch >> 8));
    uint64_t t0 = rdtsc(), t1 = t0;
    for (uint64_t spins = 0; !(inb(PIT_GATE) & 0x20); spins++) {
        t1 = rdtsc();
        if (spins > 100000000)
            return 0;
    }
    return (t1 - t0) * 20;
}

void tsc_init(void)
{
    uint64_t best = 0;
    for (int i = 0; i < 3; i++) {       /* the least disturbed of three */
        uint64_t hz = measure();
        if (hz && (!best || hz < best))
            best = hz;
    }
    if (best < 1000000)                 /* nothing sensible */
        return;
    tsc_hz = best;
    tsc_base = rdtsc() - ticks * (best / HZ);
    kprintf("gibux: tsc %lu.%03lu MHz\n", best / 1000000, best / 1000 % 1000);
}

uint64_t clock_ns(void)
{
    if (!tsc_hz)
        return ticks * (1000000000 / HZ);
    uint64_t d = rdtsc() - tsc_base;
    uint64_t sec = d / tsc_hz, rem = d % tsc_hz;
    return sec * 1000000000 + rem * 1000000000 / tsc_hz;
}

int clock_fine(void)
{
    return tsc_hz != 0;
}

uint64_t tsc_rate(void)
{
    return tsc_hz;
}

uint64_t cycles(void)
{
    return rdtsc();
}

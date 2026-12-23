/* The time from the CPU's time-stamp counter, by the mapping NOT
   publishes in KUSER_SHARED_DATA (kusd.h): the reader, for Rainyday's
   patched ReactOS (GetTickCount, GetSystemTimeAsFileTime,
   QueryPerformanceCounter, NtQuerySystemTime) and NOT itself. Plain C,
   no library: it builds for Windows (mingw) as for Linux. Ticket 0084. */
#ifndef NOT_KUSD_CLOCK_H
#define NOT_KUSD_CLOCK_H
#include <stdint.h>

/* ---- the counter's mapping (0xF00; nothing of Windows' there: its
   fields end near 0x720) ---- */

#define KUSD_CLOCK 0xF00
struct kusd_clock {
    uint32_t seq;                       /* odd: being written */
    uint32_t valid;                     /* 0: use the tick fields */
    uint64_t tsc0, ns0;                 /* the counter at a moment, and the monotonic ns then */
    uint64_t mult;                      /* ns = ns0 + ((tsc - tsc0) * mult >> 32) */
    int64_t real_off;                   /* the wall clock minus the monotonic one (ns) */
};

static inline uint64_t kusd_rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/* the monotonic time (ns) and the wall clock's offset; 0 if the mapping is not there */
static inline int kusd_clock_read(const volatile uint8_t *k, uint64_t *ns, int64_t *real_off)
{
    const volatile struct kusd_clock *c = (const volatile struct kusd_clock *)(k + KUSD_CLOCK);
    uint32_t s;
    uint64_t t, n;
    do {
        s = c->seq;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (!c->valid)
            return 0;
        t = kusd_rdtsc();
        uint64_t d = (int64_t)(t - c->tsc0) > 0 ? t - c->tsc0 : 0;   /* (another CPU a hair behind) */
#if defined(__SIZEOF_INT128__)
        n = c->ns0 + (uint64_t)((unsigned __int128)d * c->mult >> 32);
#else                                   /* (i386: no __int128; the same 96-bit product's bits 32-95, 0200) */
        {
            uint64_t dl = d & 0xFFFFFFFFu, dh = d >> 32, ml = c->mult & 0xFFFFFFFFu, mh = c->mult >> 32;
            n = c->ns0 + (dh * mh << 32) + dh * ml + dl * mh + (dl * ml >> 32);
        }
#endif
        if (real_off)
            *real_off = c->real_off;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while ((s & 1) || s != c->seq);
    *ns = n;
    return 1;
}

#endif

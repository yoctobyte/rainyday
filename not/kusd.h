/* KUSER_SHARED_DATA (0x7FFE0000 in every NT process): the page kernel32
   and ntdll read the time from without a call (GetTickCount,
   GetSystemTimeAsFileTime, QueryInterruptTime). NT's kernel updates it
   every tick; here NOT does (its loop, every 15.625 ms at most) in a
   shared file every process maps read-only (peload); without NOT
   (peload's own tests) a private copy, filled once. Ticket 0084.

   The fields above are a 1990s design: a timer interrupt rewrites them
   each tick. A CPU's time-stamp counter gives the time directly, to the
   nanosecond, so NOT also publishes the counter's mapping to the time
   (kusd_clock, at 0xF00: a seqlock; Rainyday's own clock is that counter
   on a fixed scale, so NOT measures the scale and checks it) and
   Windows 10's QPC fields (QpcFrequency, QpcBias, QpcBypassEnabled).
   Rainyday's patched ReactOS time functions read the mapping
   (kusd_clock_read); the unpatched ones read the tick fields, which NOT
   keeps current all the same. */
#ifndef NOT_KUSD_H
#define NOT_KUSD_H
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "kusd_clock.h"

#define KUSD_PATH "/run/not-kuser"              /* (NOT_KUSER: another) */

static inline void kusd_w32(volatile uint8_t *k, unsigned off, uint32_t v) { *(volatile uint32_t *)(k + off) = v; }

/* a KSYSTEM_TIME (LowPart, High1Time, High2Time): High2 first, High1
   last, so a reader that sees them differ reads again */
static inline void kusd_time(volatile uint8_t *k, unsigned off, uint64_t v)
{
    kusd_w32(k, off + 8, (uint32_t)(v >> 32));
    __atomic_thread_fence(__ATOMIC_RELEASE);
    kusd_w32(k, off, (uint32_t)v);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    kusd_w32(k, off + 4, (uint32_t)(v >> 32));
}

static inline void kusd_update(volatile uint8_t *k)
{
    struct timespec ts, up;
    clock_gettime(CLOCK_REALTIME, &ts);
    clock_gettime(CLOCK_MONOTONIC, &up);
    uint64_t now = (uint64_t)ts.tv_sec * 10000000 + (uint64_t)ts.tv_nsec / 100 + 116444736000000000ull;
    uint64_t itime = (uint64_t)up.tv_sec * 10000000 + (uint64_t)up.tv_nsec / 100;
    kusd_time(k, 0x008, itime);                 /* InterruptTime */
    kusd_time(k, 0x014, now);                   /* SystemTime */
    kusd_time(k, 0x320, itime / 156250);        /* TickCount (15.625 ms ticks) */
}

#define KUSD_WOW64_SYSCALL 0x7FFD0000u    /* (a page peload maps in a WoW64 process: jmp dword ptr fs:[0xC0]) */

/* the Windows version programs are told (0200): NOT_WINVER "major.minor[.build[.servicepack]]", else Windows 7 SP1,
   6.1.7601 (Inno Setup 6.4's least: 5.2, Server 2003's, ReactOS's own, was refused) */
#include <stdlib.h>
static inline void winver(uint32_t v[4])
{
    v[0] = 6, v[1] = 1, v[2] = 7601, v[3] = 1;
    const char *e = getenv("NOT_WINVER");
    if (!e || !*e)
        return;
    uint32_t w[4] = { 0, 0, 0, 0 };
    int i = 0;
    for (; i < 4 && *e >= '0' && *e <= '9'; i++) {
        w[i] = (uint32_t)strtoul(e, (char **)&e, 10);
        if (*e != '.')
            break;
        e++;
    }
    if (i >= 1)
        memcpy(v, w, sizeof w);
}

static inline void kusd_fill(uint8_t *k)
{
    memset(k, 0, 0x1000);
    kusd_w32(k, 0x004, 0x0FA00000);             /* TickCountMultiplier: 15.625 ms << 24 */
    *(uint16_t *)(k + 0x02C) = 0x8664;          /* ImageNumberLow/High */
    *(uint16_t *)(k + 0x02E) = 0x8664;
    const char *sr = "C:\\ReactOS";
    for (int i = 0; sr[i]; i++)
        *(uint16_t *)(k + 0x030 + 2 * i) = (uint16_t)sr[i];        /* NtSystemRoot */
    kusd_w32(k, 0x264, 1);                      /* NtProductType: NtProductWinNt */
    k[0x268] = 1;                               /* ProductTypeIsValid */
    uint32_t v[4];
    winver(v);
    kusd_w32(k, 0x26C, v[0]);                   /* NtMajorVersion, NtMinorVersion (winver) */
    kusd_w32(k, 0x270, v[1]);
    static const int feats[] = { 2, 3, 6, 8, 9, 10, 12, 13, 14 };    /* cmpxchg8b, MMX, SSE, rdtsc, PAE, SSE2, NX, SSE3, cmpxchg16b */
    for (unsigned i = 0; i < sizeof feats / sizeof feats[0]; i++)
        k[0x274 + feats[i]] = 1;                /* ProcessorFeatures */
    kusd_w32(k, 0x2E8, (uint32_t)sysconf(_SC_PHYS_PAGES));        /* NumberOfPhysicalPages */
    kusd_w32(k, 0x300, KUSD_WOW64_SYSCALL);     /* SystemCall: a 32-bit ntdll's way in (0200: peload's stub there in
                                                   a WoW64 process, through TEB32's WOW32Reserved; 64-bit code: unused) */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    kusd_w32(k, 0x330, (uint32_t)(ts.tv_nsec ^ ts.tv_sec << 20 ^ (long)getpid() << 8));   /* Cookie */
    kusd_update(k);
}

#endif

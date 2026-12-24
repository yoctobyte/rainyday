/* Rainyday: the vDSO's code of the 32-bit arches with a counter programs may
   read (ARMv7, i686, MIPS; asm/vdso32.h has what is the CPU's own), copied by the portable vdso.c into the
   vDSO's page. It runs in user mode, at any address: everything here is in
   the section .text.vdso, calls nothing outside it (no libgcc: the divisions
   are its own) and has no data but the vvar page, the page before its own.
   The arithmetic is clock_ns()'s, so that both give the same nanosecond. */
#include <stdint.h>
#include "asm/unistd.h"
#define VDSO_CODE                       /* (not its declarations of the code) */
#include "asm/vdso.h"
#include "../../vdso.h"

#define VDSO  __attribute__((section(".text.vdso"), used, no_stack_protector))
#define VDSO_FN static __attribute__((section(".text.vdso"), noinline, no_stack_protector))
#define INL   static inline __attribute__((always_inline))
#define BILLION 1000000000u
#define BIG (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
/* vdso_here(): an address in this page; vdso_pause(), vdso_rmb();
   vdso_counter(v); vdso_call2(nr, a, b): a system call; div64by(n, v, &rem):
   n / v, for (n >> 32) < v */
#include "asm/vdso32.h"

struct now { uint64_t sec; uint32_t ns; };

/* 0: no fast way, use the system call */
VDSO_FN int vread(int coarse, int real, struct now *t)
{
    const volatile struct vvar *v = (const volatile struct vvar *)((vdso_here() & ~4095u) - 4096);
    for (;;) {
        uint32_t seq = v->seq, rem;
        if (seq & 1) {
            vdso_pause();
            continue;
        }
        vdso_rmb();
        if (!v->mode)
            return 0;
        uint64_t hz = v->tsc_hz, ns;
        if (coarse || !hz) {
            ns = v->ticks * (uint32_t)v->tick_ns;
            if ((uint32_t)(ns >> 32) >= BILLION)
                return 0;
            t->sec = div64by(ns, BILLION, &t->ns);
        } else {
            uint32_t h = (uint32_t)hz;
            uint64_t d = vdso_counter(v) - v->tsc_base;
            if (hz >> 32 || (uint32_t)(d >> 32) >= h)
                return 0;               /* (a counter past 4 GHz, or up for 2^32 s) */
            t->sec = div64by(d, h, &rem);
            t->ns = div64by((uint64_t)rem * BILLION, h, &rem);
        }
        if (real) {
            t->sec += v->epoch_sec;
            t->ns += (uint32_t)v->epoch_ns;
            if (t->ns >= BILLION) {
                t->ns -= BILLION;
                t->sec++;
            }
        }
        vdso_rmb();
        if (v->seq == seq)
            return 1;
    }
}

/* the clocks: 0 REALTIME, 1 MONOTONIC, 4 MONOTONIC_RAW, 5 and 6 the coarse
   ones, 7 BOOTTIME, 8 and 9 their alarms, 11 TAI (as the system call has them) */
INL int read_clock(uint32_t id, struct now *t)
{
    return id <= 11 && (0xBF3u >> id & 1) && vread(0x60u >> id & 1, 0x921u >> id & 1, t);
}

VDSO long vdso_clock_gettime(uint32_t id, uint32_t *ts)
{
    struct now t;
    if (!read_clock(id, &t))
        return vdso_call2(__NR_clock_gettime, id, (uint32_t)ts);
    ts[0] = (uint32_t)t.sec;
    ts[1] = t.ns;
    return 0;
}

VDSO long vdso_clock_gettime64(uint32_t id, uint32_t *ts)
{
    struct now t;
    if (!read_clock(id, &t))
        return vdso_call2(__NR_clock_gettime64, id, (uint32_t)ts);
    ts[BIG] = (uint32_t)t.sec;          /* (two 64-bit numbers, a word at a time) */
    ts[!BIG] = (uint32_t)(t.sec >> 32);
    ts[2 + BIG] = t.ns;
    ts[2 + !BIG] = 0;
    return 0;
}

VDSO long vdso_gettimeofday(uint32_t *tv, uint32_t *tz)
{
    struct now t;
    if (tv) {
        if (!vread(0, 1, &t))
            return vdso_call2(__NR_gettimeofday, (uint32_t)tv, (uint32_t)tz);
        tv[0] = (uint32_t)t.sec;
        tv[1] = t.ns / 1000;
    }
    if (tz)
        tz[0] = tz[1] = 0;
    return 0;
}

VDSO long vdso_clock_getres(uint32_t id, uint32_t *ts)
{
    return vdso_call2(__NR_clock_getres, id, (uint32_t)ts);
}

#ifdef VDSO_TIME
VDSO long vdso_time(uint32_t *out)
{
    struct now t;
    if (!vread(0, 1, &t))
        return vdso_call2(__NR_time, (uint32_t)out, 0);
    if (out)
        *out = (uint32_t)t.sec;
    return (long)(uint32_t)t.sec;
}
#endif

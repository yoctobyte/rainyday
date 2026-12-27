/* Rainyday x86-64: the time-stamp counter as the clock's fine part. Its rate
   is measured once at boot against the 8254's channel 2: its count and the
   counter read together at both ends of 50 ms, three times, the median
   kept (a busy host holds a virtual CPU up for tens of ms); after that clock_ns() is nanoseconds since boot
   to the counter's resolution, where the timer tick alone gives 10 ms. */
#include <stdint.h>
#include "asm/io.h"
#include "tsc.h"
#include "x86.h"
#include "../../proc.h"
#include "../../kprintf.h"
#include "../../panic.h"
#include "../../mm.h"
#include "../../vdso.h"

#define PIT_CH2   0x42
#define PIT_CMD   0x43
#define PIT_GATE  0x61
#define PIT_HZ    1193182

static uint64_t tsc_hz;         /* 0: not measured; the tick count stands in */
static uint64_t tsc_base;       /* the counter at boot (when measured) */
static uint64_t tsc_inv;        /* floor((2^64 - 1) / tsc_hz): clock_ns's divisions as multiplications */

static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/* channel 2's count, latched */
static uint32_t pit_count(void)
{
    outb(PIT_CMD, 0x80);
    uint32_t lo = inb(PIT_CH2);
    return lo | (uint32_t)inb(PIT_CH2) << 8;
}

/* the counter and the PIT's count at one moment: of a few tries, the one
   whose two counter reads are closest (a virtual CPU held up between them
   is seen, and that try passed over) */
static void pair(uint64_t *tsc, uint32_t *count)
{
    uint64_t best = ~0UL;
    for (int i = 0; i < 8; i++) {
        uint64_t a = rdtsc();
        uint32_t c = pit_count();
        uint64_t b = rdtsc();
        if (b - a < best) {
            best = b - a;
            *tsc = a + (b - a) / 2;
            *count = c;
        }
    }
}

/* one measurement, over about 50 ms; 0 if the PIT did not count. Only the
   two ends matter: what happens between them does not. */
static uint64_t measure(void)
{
    /* gate on, speaker off; channel 2, lobyte/hibyte, mode 0, from 0xFFFF */
    outb(PIT_GATE, (uint8_t)((inb(PIT_GATE) & ~0x02) | 0x01));
    outb(PIT_CMD, 0xB0);
    outb(PIT_CH2, 0xFF);
    outb(PIT_CH2, 0xFF);
    uint64_t t0, t1;
    uint32_t c0, c1;
    pair(&t0, &c0);
    uint32_t want = PIT_HZ / 20;
    for (uint64_t spins = 0; ((c0 - pit_count()) & 0xFFFF) < want; spins++)
        if (spins > 10000000 || (spins > 100000 && pit_count() == c0))
            return 0;                   /* (one that never moves: no PIT at all) */
    pair(&t1, &c1);
    if (inb(PIT_GATE) & 0x20)
        return 0;                       /* it went past 0 (held up for 55 ms): count unknown */
    uint32_t done = (c0 - c1) & 0xFFFF;
    if (done < want / 2)
        return 0;
    return (t1 - t0) * PIT_HZ / done;
}

/* the TSC's rate as a hypervisor states it (its timing leaf, 0x40000010:
   kHz, VMware's and KVM's convention); 0: none */
static uint64_t hypervisor_rate(void)
{
    uint32_t r[4];
    cpuid(1, 0, r);
    if (!(r[2] & (1u << 31)))
        return 0;
    cpuid(0x40000000, 0, r);
    if (r[0] < 0x40000010)
        return 0;
    cpuid(0x40000010, 0, r);
    return (uint64_t)r[0] * 1000;
}

/* KVM's clock (kvmclock: its leaves 0x40000000/0x40000001, "KVMKVMKVM" and
   CLOCKSOURCE2): the hypervisor writes, for this CPU, how it scales the TSC
   to nanoseconds, ns = (tsc << shift) * mul >> 32 (a negative shift: >>);
   the rate follows. 0: not KVM, or no clock. */
static struct {
    uint32_t version, pad0;
    uint64_t tsc_timestamp, system_time;
    uint32_t mul;
    int8_t shift;
    uint8_t flags, pad[2];
} __attribute__((aligned(64))) kvmclock;

static int kvm_feature(int bit)         /* KVM, with this of its features (leaf 0x40000001)? */
{
    uint32_t r[4];
    cpuid(1, 0, r);
    if (!(r[2] & (1u << 31)))
        return 0;
    cpuid(0x40000000, 0, r);
    if (r[1] != 0x4B4D564B || r[2] != 0x564B4D56 || r[3] != 0x4D || r[0] < 0x40000001)
        return 0;                               /* "KVMKVMKVM\0\0\0" */
    cpuid(0x40000001, 0, r);
    return (r[0] >> bit & 1) != 0;
}

static int kvm_clock2(void) { return kvm_feature(3); }  /* KVM_FEATURE_CLOCKSOURCE2: kvmclock's MSRs */

/* struct kvm_steal_time: KVM writes it as the CPU gets to run again,
   version odd meanwhile */
static struct kvm_steal {
    uint64_t steal;
    uint32_t version, flags, pad[12];
} __attribute__((aligned(64))) stolen[MAXCPU];
static int steal_on;

void steal_init(int cpu)
{
    if (!kvm_feature(5))                        /* KVM_FEATURE_STEAL_TIME */
        return;
    wrmsr(0x4B564D03, image_phys(&stolen[cpu]) | 1);    /* MSR_KVM_STEAL_TIME, on */
    steal_on = 1;
}

uint64_t arch_steal_ns(int cpu)
{
    if (!steal_on)
        return 0;
    volatile struct kvm_steal *s = &stolen[cpu];
    for (;;) {
        uint32_t v = s->version;
        __asm__ volatile ("" : : : "memory");
        uint64_t ns = s->steal;
        __asm__ volatile ("" : : : "memory");
        if (!(v & 1) && v == s->version)
            return ns;
    }
}

static uint64_t kvm_rate(void)
{
    if (!kvm_clock2())
        return 0;
    wrmsr(0x4B564D01, image_phys(&kvmclock) | 1);   /* MSR_KVM_SYSTEM_TIME_NEW, on */
    uint32_t mul = 0;
    int8_t shift = 0;
    for (int i = 0; i < 1000000; i++) {
        uint32_t v = *(volatile uint32_t *)&kvmclock.version;
        __asm__ volatile ("" : : : "memory");
        mul = *(volatile uint32_t *)&kvmclock.mul;
        shift = *(volatile int8_t *)&kvmclock.shift;
        __asm__ volatile ("" : : : "memory");
        if (v && !(v & 1) && v == *(volatile uint32_t *)&kvmclock.version)
            break;
        mul = 0;
    }
    wrmsr(0x4B564D01, 0);                       /* off again: only the rate was wanted */
    if (!mul)
        return 0;
    uint64_t hz = (1000000000ULL << 32) / mul;  /* rate * 2^shift */
    return shift >= 0 ? hz >> shift : hz << -shift;
}

/* the time of day by KVM's wall clock, for a machine without a CMOS
   clock (Firecracker): the host's time when the guest's clock read 0
   (MSR_KVM_WALL_CLOCK_NEW), plus that clock now. Seconds since 1970;
   0: not KVM. */
uint64_t kvm_wall_epoch(void)
{
    static struct { uint32_t version, sec, nsec; } __attribute__((aligned(16))) wc;
    if (!kvm_clock2())
        return 0;
    wrmsr(0x4B564D00, image_phys(&wc));
    wrmsr(0x4B564D01, image_phys(&kvmclock) | 1);
    uint64_t ns = 0, sec = 0, nsec = 0;
    for (int i = 0; i < 1000000; i++) {
        uint32_t v = *(volatile uint32_t *)&kvmclock.version;
        uint32_t w = *(volatile uint32_t *)&wc.version;
        __asm__ volatile ("" : : : "memory");
        uint64_t stamp = *(volatile uint64_t *)&kvmclock.tsc_timestamp;
        uint64_t sys = *(volatile uint64_t *)&kvmclock.system_time;
        uint32_t mul = *(volatile uint32_t *)&kvmclock.mul;
        int8_t shift = *(volatile int8_t *)&kvmclock.shift;
        sec = *(volatile uint32_t *)&wc.sec;
        nsec = *(volatile uint32_t *)&wc.nsec;
        uint64_t d = rdtsc() - stamp;
        __asm__ volatile ("" : : : "memory");
        if (!v || (v & 1) || v != *(volatile uint32_t *)&kvmclock.version ||
            (w & 1) || w != *(volatile uint32_t *)&wc.version)
            continue;
        d = shift >= 0 ? d << shift : d >> -shift;
        ns = sys + (d >> 32) * mul + ((d & 0xFFFFFFFFu) * mul >> 32);
        break;
    }
    wrmsr(0x4B564D01, 0);
    return sec ? sec + (nsec + ns) / 1000000000 : 0;
}

/* the TSC's rate as the CPU reports it: the crystal ratio (0x15), else
   the base frequency (0x16, MHz); 0: not reported */
static uint64_t cpuid_rate(void)
{
    uint32_t r[4];
    cpuid(0, 0, r);
    uint32_t max = r[0];
    if (max >= 0x15) {
        cpuid(0x15, 0, r);
        if (r[0] && r[1] && r[2])
            return (uint64_t)r[2] * r[1] / r[0];
    }
    if (max >= 0x16) {
        cpuid(0x16, 0, r);
        if (r[0])
            return (uint64_t)r[0] * 1000000;
    }
    return 0;
}

void tsc_init(void)
{
    /* the median of three good measurements (of at most ten tries) */
    uint64_t m[3];
    int got = 0, absent = 0;
    uint64_t stated = hypervisor_rate();
    for (int tries = 0; !stated && got < 3 && tries < 10; tries++) {
        uint64_t hz = measure();
        if (!hz) {
            if (tries == 0 && pit_count() == pit_count()) {
                absent = 1;             /* (nothing there: don't wait for it ten times) */
                break;
            }
            continue;
        }
        int j = got++;
        for (m[j] = hz; j > 0 && m[j] < m[j - 1]; j--) {
            uint64_t t = m[j];
            m[j] = m[j - 1];
            m[j - 1] = t;
        }
    }
    uint64_t best = stated ? stated : got ? m[got / 2] : 0;
    if (!best)                          /* no PIT (a microVM): what KVM, or the CPU, says */
        best = kvm_rate();
    if (!best)
        best = cpuid_rate();
    if (best < 1000000 && absent)       /* time would stand still */
        panic("tsc_init: no way to tell the TSC's rate (no PIT, no hypervisor or CPUID leaf)");
    if (best < 1000000)                 /* nothing sensible: the PIT's ticks it is */
        return;
    tsc_inv = ~0ULL / best;
    tsc_hz = best;
    tsc_base = rdtsc() - ticks * (best / HZ);
    kprintf("rainyday: tsc %llu.%03llu MHz\n", best / 1000000, best / 1000 % 1000);
    steal_init(0);
}

/* after S3 the counter starts again from about 0: the clock goes on from
   ns, where it stood (time asleep not counted: CLOCK_MONOTONIC's way) */
void tsc_resume(uint64_t ns)
{
    if (!tsc_hz)
        return;
    uint64_t t = rdtsc();
    if (t >= tsc_base && clock_ns() >= ns)
        return;                         /* (it kept counting: woken in place, or it never slept) */
    tsc_base = t - (ns / 1000000000 * tsc_hz + ns % 1000000000 * tsc_hz / 1000000000);
    vdso_update();
}

/* x / tsc_hz exactly, by the reciprocal: its estimate is at most a few
   short, then made up (a division is tens of cycles, and clock_ns runs
   several times in every system call and switch: ticket 0157) */
static uint64_t div_hz(uint64_t x, uint64_t *rem)
{
    uint64_t q;
#ifdef __i386__                         /* (four products of halves) */
    uint32_t xl = (uint32_t)x, xh = (uint32_t)(x >> 32), il = (uint32_t)tsc_inv, ih = (uint32_t)(tsc_inv >> 32);
    uint64_t m = (uint64_t)xh * il + ((uint64_t)xl * il >> 32), n = (uint64_t)xl * ih + (uint32_t)m;
    q = (uint64_t)xh * ih + (m >> 32) + (n >> 32);
#else
    uint64_t lo;
    __asm__ ("mulq %3" : "=d"(q), "=a"(lo) : "a"(x), "rm"(tsc_inv) : "cc");
    (void)lo;
#endif
    uint64_t r = x - q * tsc_hz;
    while (r >= tsc_hz) {
        q++;
        r -= tsc_hz;
    }
    *rem = r;
    return q;
}

uint64_t clock_ns(void)
{
    if (!tsc_hz)
        return ticks * (1000000000 / HZ);
    uint64_t d = rdtsc() - tsc_base, rem, r2;
    uint64_t sec = div_hz(d, &rem);
    return sec * 1000000000 + div_hz(rem * 1000000000, &r2);   /* (rem < tsc_hz < 2^34: no overflow) */
}

int clock_base(uint64_t *base, uint64_t *hz)
{
    *base = tsc_base;
    *hz = tsc_hz;
    return tsc_hz != 0;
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

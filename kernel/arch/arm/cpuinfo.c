/* Rainyday arm: what the CPU is and can: /proc/cpuinfo, AT_HWCAP. */
#include <stdint.h>
#include <stddef.h>
#include "asm/smp.h"
#include "asm/clock.h"
#include "../../kprintf.h"
#include "arm.h"

/* AT_HWCAP's bits (arch/arm/include/uapi/asm/hwcap.h) and AT_HWCAP2's (from
   64): each from the value of an ID register's 4-bit field on; ALWAYS: every
   CPU this runs on */
enum { MVFR0, MVFR1, ISAR0, ISAR5, ALWAYS };
static const struct { uint8_t bit, reg, shift, min; const char *name; } caps[] = {
    { 1, ALWAYS, 0, 0, "half" },     { 2, ALWAYS, 0, 0, "thumb" },    { 4, ALWAYS, 0, 0, "fastmult" },
    { 6, MVFR0, 4, 1, "vfp" },       { 7, ALWAYS, 0, 0, "edsp" },     { 12, MVFR1, 8, 1, "neon" },
    { 13, MVFR0, 4, 2, "vfpv3" },    { 15, ALWAYS, 0, 0, "tls" },     { 16, MVFR1, 28, 1, "vfpv4" },
    { 17, ISAR0, 24, 2, "idiva" },   { 18, ISAR0, 24, 1, "idivt" },   { 19, MVFR0, 0, 2, "vfpd32" },
    { 20, ALWAYS, 0, 0, "lpae" },
    { 64, ISAR5, 4, 1, "aes" },      { 65, ISAR5, 4, 2, "pmull" },    { 66, ISAR5, 8, 1, "sha1" },
    { 67, ISAR5, 12, 1, "sha2" },    { 68, ISAR5, 16, 1, "crc32" },
};

static int has(unsigned i)
{
    uint32_t r = 0;
    switch (caps[i].reg) {
    case MVFR0: __asm__ volatile (".fpu neon\n\tvmrs %0, mvfr0" : "=r"(r)); break;
    case MVFR1: __asm__ volatile (".fpu neon\n\tvmrs %0, mvfr1" : "=r"(r)); break;
    case ISAR0: r = read_cp(0, c0, c2, 0); break;
    case ISAR5: r = read_cp(0, c0, c2, 5); break;
    }
    return (r >> caps[i].shift & 0xF) >= caps[i].min;
}

static uint32_t word(unsigned from)
{
    uint32_t h = 0;
    for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++)
        if (caps[i].bit >= from && caps[i].bit < from + 32 && has(i))
            h |= 1u << (caps[i].bit - from);
    return h;
}

uint64_t arch_hwcap(void) { return word(0); }
unsigned long long arch_hwcap2(void) { return word(64); }

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    uint32_t id = read_cp(0, c0, c0, 0);        /* MIDR */
    uint64_t base, hz;
    clock_base(&base, &hz);
    for (int c = 0; c < MAXCPU; c++) {  /* (the CPUs taken as alike) */
        if (!cpus[c].online)
            continue;
        APPEND("processor\t: %d\nBogoMIPS\t: %llu.%02llu\nFeatures\t:", c,
               (unsigned long long)hz / 500000, (unsigned long long)hz / 5000 % 100);
        for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++)
            if (has(i))
                APPEND(" %s", caps[i].name);
        APPEND("\nCPU implementer\t: 0x%02x\nCPU architecture: 7\nCPU variant\t: 0x%x\n"
               "CPU part\t: 0x%03x\nCPU revision\t: %u\n\n", (unsigned)(id >> 24 & 0xFF),
               (unsigned)(id >> 20 & 0xF), (unsigned)(id >> 4 & 0xFFF), (unsigned)(id & 0xF));
    }
    return len < (long)n ? len : (long)n;
}

int arch_random_word(uint64_t *v)       /* (none in the CPU) */
{
    (void)v;
    return 0;
}

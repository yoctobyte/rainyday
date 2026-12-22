/* Rainyday aarch64: what the CPU is and can: /proc/cpuinfo, AT_HWCAP, its
   random numbers. Only what needs nothing of the kernel is offered: no
   SVE, SME, pointer authentication, tags. */
#include <stdint.h>
#include <stddef.h>
#include "asm/smp.h"
#include "asm/clock.h"
#include "../../kprintf.h"
#include "arm64.h"

/* AT_HWCAP's bits (arch/arm64/include/uapi/asm/hwcap.h): each from the
   value of an ID register's field on */
#define ISAR0 0
#define ISAR1 1
#define PFR0  2
#define MMFR2 3
static const struct { uint8_t bit, reg, shift, min; const char *name; } caps[] = {
    { 0, PFR0, 16, 0, "fp" },        { 1, PFR0, 20, 0, "asimd" },
    { 3, ISAR0, 4, 1, "aes" },       { 4, ISAR0, 4, 2, "pmull" },
    { 5, ISAR0, 8, 1, "sha1" },      { 6, ISAR0, 12, 1, "sha2" },
    { 7, ISAR0, 16, 1, "crc32" },    { 8, ISAR0, 20, 2, "atomics" },
    { 9, PFR0, 16, 1, "fphp" },      { 10, PFR0, 20, 1, "asimdhp" },
    { 12, ISAR0, 28, 1, "asimdrdm" }, { 13, ISAR1, 12, 1, "jscvt" },
    { 14, ISAR1, 16, 1, "fcma" },    { 15, ISAR1, 20, 1, "lrcpc" },
    { 16, ISAR1, 0, 1, "dcpop" },    { 17, ISAR0, 32, 1, "sha3" },
    { 18, ISAR0, 36, 1, "sm3" },     { 19, ISAR0, 40, 1, "sm4" },
    { 20, ISAR0, 44, 1, "asimddp" }, { 21, ISAR0, 12, 2, "sha512" },
    { 23, ISAR0, 48, 1, "asimdfhm" }, { 24, PFR0, 48, 1, "dit" },
    { 25, MMFR2, 32, 1, "uscat" },   { 26, ISAR1, 20, 2, "ilrcpc" },
    { 27, ISAR0, 52, 1, "flagm" },   { 29, ISAR1, 36, 1, "sb" },
};

static int has(unsigned i)
{
    uint64_t r = caps[i].reg == ISAR0 ? read_sysreg(id_aa64isar0_el1) :
                 caps[i].reg == ISAR1 ? read_sysreg(id_aa64isar1_el1) :
                 caps[i].reg == PFR0 ? read_sysreg(id_aa64pfr0_el1) : read_sysreg(id_aa64mmfr2_el1);
    unsigned v = r >> caps[i].shift & 0xF;
    return caps[i].reg == PFR0 && caps[i].shift < 24 ? v != 0xF && v >= caps[i].min : v >= caps[i].min;
}

uint64_t arch_hwcap(void)
{
    uint64_t h = 0;
    for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++)
        if (has(i))
            h |= 1UL << caps[i].bit;
    return h;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    uint64_t id = read_sysreg(midr_el1), base, hz;
    clock_base(&base, &hz);
    for (int c = 0; c < MAXCPU; c++) {  /* (the CPUs taken as alike) */
        if (!cpus[c].online)
            continue;
        APPEND("processor\t: %d\nBogoMIPS\t: %llu.%02llu\nFeatures\t:", c,
               (unsigned long long)hz / 500000, (unsigned long long)hz / 5000 % 100);
        for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++)
            if (has(i))
                APPEND(" %s", caps[i].name);
        APPEND("\nCPU implementer\t: 0x%02x\nCPU architecture: 8\nCPU variant\t: 0x%x\n"
               "CPU part\t: 0x%03x\nCPU revision\t: %u\n\n", (unsigned)(id >> 24 & 0xFF),
               (unsigned)(id >> 20 & 0xF), (unsigned)(id >> 4 & 0xFFF), (unsigned)(id & 0xF));
    }
    return len < (long)n ? len : (long)n;
}

/* a word of the CPU's own randomness (RNDR, ARMv8.5); 0: none, or it ran dry */
int arch_random_word(uint64_t *v)
{
    if (!ID_FIELD(id_aa64isar0_el1, 60))
        return 0;
    for (int tries = 0; tries < 10; tries++) {
        uint64_t x, ok;
        __asm__ volatile ("mrs %0, s3_3_c2_c4_0\n\tcset %1, ne" : "=r"(x), "=r"(ok) : : "cc");
        if (ok) {
            *v = x;
            return 1;
        }
    }
    return 0;
}

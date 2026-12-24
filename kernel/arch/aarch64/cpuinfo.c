/* Rainyday aarch64: what the CPU is and can: /proc/cpuinfo, AT_HWCAP, its
   random numbers. Only what needs nothing of the kernel is offered: no
   SVE, SME, pointer authentication, tags. */
#include <stdint.h>
#include <stddef.h>
#include "asm/smp.h"
#include "asm/clock.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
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

/* The CPU's speculation flaws (sysfs.c; Linux's texts), by what the CPU says of
   itself (ID_AA64PFR0_EL1: CSV3, CSV2) and, of those made before it did, by
   Arm's list. Meltdown (among Arm's own, the Cortex-A75):
   pti=on. Spectre v2: cpu.c. */
static int part_in(const uint16_t *list, int n)
{
    uint64_t id = read_sysreg(midr_el1);
    for (int i = 0; i < n; i++)
        if ((id >> 24 & 0xFF) == 0x41 && (id >> 4 & 0xFFF) == list[i])
            return 1;
    return 0;
}

const char *cpu_vulnerability(const char *name);
const char *cpu_vulnerability(const char *name)
{
    static const uint16_t in_order[] = { 0xD04, 0xD03, 0xD05 };          /* Cortex-A35, A53, A55 */
    static const uint16_t older[] = { 0xD07, 0xD08, 0xD09 };             /* A57, A72, A73 */
    static const char none[] = "Not affected", vuln[] = "Vulnerable";
    int simple = part_in(in_order, 3);
    if (!strcmp(name, "meltdown"))
        return simple || part_in(older, 3) || ID_FIELD(id_aa64pfr0_el1, 60) ? none :
               kpti_on ? "Mitigation: PTI" : vuln;
    if (!strcmp(name, "spectre_v1"))    /* (uaccess.c's masks, nospec.h) */
        return "Mitigation: __user pointer sanitization";
    if (!strcmp(name, "spectre_v2"))
        return simple || ID_FIELD(id_aa64pfr0_el1, 56) || cpu_v2 == 2 ? none :
               cpu_v2 ? "Mitigation: Branch predictor hardening" : vuln;
    if (!strcmp(name, "spec_store_bypass"))
        return simple ? none : vuln;
    if (!strcmp(name, "l1tf") || !strcmp(name, "mds"))
        return none;
    return 0;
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

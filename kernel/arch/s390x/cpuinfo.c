/* Rainyday s390x: what the CPU is and can, by STFLE's facility bits (bootmap.c
   has read them): /proc/cpuinfo, AT_HWCAP. */
#include <stdint.h>
#include <stddef.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "s390.h"

int cpu_vectors;

/* AT_HWCAP's bits, Linux's (asm/elf.h), with its names; the facility each
   needs, 0 none. ("te", transactions, is left out: they are not switched on) */
static const struct { const char *name; uint8_t bit, needs; } caps[] = {
    { "esan3", 0, 0 }, { "zarch", 1, 0 }, { "stfle", 2, 7 }, { "msa", 3, 17 }, { "ldisp", 4, 18 }, { "eimm", 5, 21 },
    { "dfp", 6, 42 }, { "edat", 7, 8 }, { "etf3eh", 8, 30 }, { "highgprs", 9, 0 }, { "vx", 11, 129 }, { "vxd", 12, 134 },
    { "vxe", 13, 135 }, { "gs", 14, 0xFF }, { "vxe2", 15, 148 }, { "vxp", 16, 152 }, { "sort", 17, 150 }, { "dflt", 18, 151 },
};
#define NCAP ((int)(sizeof caps / sizeof caps[0]))

static uint64_t cpu_id(void)            /* version, serial number, machine type */
{
    uint64_t id;
    __asm__ volatile ("stidp %0" : "=Q"(id));
    return id;
}

void cpuinfo_init(void)
{
    cpu_vectors = facility(129);
    kprintf("rainyday: machine type %04x%s%s\n", (unsigned)(cpu_id() >> 16 & 0xFFFF), cpu_vectors ? ", vectors" : "",
            facility(130) ? ", no-execute" : "");
}

uint64_t arch_hwcap(void)
{
    uint64_t h = 0;
    for (int i = 0; i < NCAP; i++)
        if (caps[i].needs != 0xFF && (!caps[i].needs || facility(caps[i].needs)) && (caps[i].bit < 11 || cpu_vectors))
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
    uint64_t h = arch_hwcap(), id = cpu_id();
    APPEND("vendor_id       : IBM/S390\n# processors    : %d\nfeatures\t:", ncpu);
    for (int i = 0; i < NCAP; i++)
        if (h >> caps[i].bit & 1)
            APPEND(" %s", caps[i].name);
    APPEND("\n");
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            APPEND("processor %d: version = %02X,  identification = %06X,  machine = %04X\n", c, (unsigned)(id >> 56),
                   (unsigned)(id >> 32 & 0xFFFFFF), (unsigned)(id >> 16 & 0xFFFF));
    return len < (long)n ? len : (long)n;
}

int arch_random_word(uint64_t *v)
{
    (void)v;
    return 0;
}

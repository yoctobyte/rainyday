/* Rainyday s390x: what the CPU is and can, by STFLE's facility bits (bootmap.c
   has read them): /proc/cpuinfo, AT_HWCAP. */
#include <stdint.h>
#include <stddef.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../multiboot.h"
#include "../../lib/string.h"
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

/* Spectre v2 (0163): a CPU with etokens (facility 156) keeps the predictions
   of one program from another itself. One without them, but with facility 82,
   can be told to follow none while the kernel runs (entry.S). As Linux:
   nobp=0 (or nospectre_v2, mitigations=off) not to; nobp=1 to do it even so. */
extern int limit_branches;              /* bootmap.c: for the pages of the CPUs to come */

int arch_param(const char *w)
{
    return !strcmp(w, "nobp=0") || !strcmp(w, "nobp=1") || !strcmp(w, "nospectre_v2") || !strcmp(w, "mitigations=off");
}

static void branches_init(void)
{
    int want = facility(82) && !facility(156);
    char w[24];
    for (const char *s = boot.cmdline; *s; ) {
        size_t n = 0;
        for (; *s && *s != ' '; s++)
            if (n < sizeof w - 1)
                w[n++] = *s;
        w[n] = 0;
        if (arch_param(w))
            want = !strcmp(w, "nobp=1");
        while (*s == ' ')
            s++;
    }
    limit_branches = want && facility(49);      /* (PPA; a function it does not know does nothing) */
    THIS_LOWCORE->limit_branches = (uint8_t)limit_branches;
    if (limit_branches)
        kprintf("rainyday: the kernel runs with branch prediction limited%s\n", facility(82) ? "" : " (not that this CPU can)");
}

const char *cpu_vulnerability(const char *name);
const char *cpu_vulnerability(const char *name)
{
    if (!strcmp(name, "spectre_v1"))    /* (nospec.h's masks) */
        return "Mitigation: __user pointer sanitization";
    if (!strcmp(name, "spectre_v2"))
        return facility(156) ? "Mitigation: etokens" :
               limit_branches && facility(82) ? "Mitigation: limited branch prediction" : "Vulnerable";
    if (!strcmp(name, "meltdown") || !strcmp(name, "l1tf") || !strcmp(name, "mds"))
        return "Not affected";          /* (what Linux says on these machines) */
    return 0;
}

void cpuinfo_init(void)
{
    branches_init();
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

/* Rainyday ppc64le: what the CPU is and can: /proc/cpuinfo, AT_HWCAP. By its
   version: POWER9 is the least this kernel runs on (the radix tables), the
   next ones have ISA 3.1. */
#include <stdint.h>
#include <stddef.h>
#include "asm/clock.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "ppc64.h"

int cpu_isa31;
static uint32_t pvr;

static const char *model(void)
{
    switch (pvr >> 16) {
    case 0x4E: return "POWER9";
    case 0x80: return "POWER10";
    case 0x82: return "POWER11";
    }
    return "POWER";
}

void cpuinfo_init(void)
{
    pvr = (uint32_t)spr_read(SPR_PVR);
    cpu_isa31 = pvr >> 16 >= 0x80;
    kprintf("rainyday: CPU %#x: %s\n", pvr, model());
}

/* Linux's bits (uapi/asm/cputable.h) */
uint64_t arch_hwcap(void)
{
    return 0x80000000 | 0x40000000 |            /* 32 and 64 bits */
           0x10000000 | 0x08000000 | 0x04000000 | 0x80 |        /* AltiVec, FPU, MMU, VSX */
           0x00004000 | 0x00002000 |            /* SMT, the caches in step */
           0x00001000 | 0x200 | 0x100 |         /* ISA 2.05, POWER6's, 2.06 */
           0x400 | 0x2;                         /* decimal, little-endian */
}

unsigned long arch_hwcap2(void)                 /* (not SCV, nor MMA) */
{
    return 0x80000000 | 0x20000000 | 0x08000000 | 0x04000000 | 0x02000000 |     /* ISA 2.07, DSCR, ISEL, TAR, crypto */
           0x00800000 | 0x00400000 | 0x00200000 |                               /* ISA 3.0, 128-bit floats, DARN */
           (cpu_isa31 ? 0x00040000 : 0);
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    uint64_t base, hz = 0;
    int l;
    clock_base(&base, &hz);
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            APPEND("processor\t: %d\ncpu\t\t: %s (architected), altivec supported\nrevision\t: %u.%u (pvr %04x %04x)\n\n",
                   c, model(), pvr >> 8 & 15, pvr & 255, pvr >> 16, pvr & 0xFFFF);
    const char *m = fdt_prop(0, "model", &l);
    APPEND("timebase\t: %llu\nplatform\t: pSeries\nmodel\t\t: %s\nmachine\t\t: CHRP %s\nMMU\t\t: Radix\n",
           (unsigned long long)hz, m ? m : "", m ? m : "");
    return len < (long)n ? len : (long)n;
}

int arch_random_word(uint64_t *v)
{
    for (int i = 0; i < 10; i++) {
        uint64_t r;
        __asm__ volatile (".long 0x7C0105E6 | 9 << 21\n\tmr %0, 9" : "=r"(r) : : "r9");     /* DARN r9, 1 */
        if (r != ~0UL) {
            *v = r;
            return 1;
        }
    }
    return 0;
}

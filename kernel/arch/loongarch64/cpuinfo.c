/* Rainyday loongarch64: what the CPU is and can, as CPUCFG tells it (programs
   may ask it too): /proc/cpuinfo, AT_HWCAP. */
#include <stdint.h>
#include <stddef.h>
#include "asm/clock.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "loongarch.h"

int cpu_vectors = 1;

/* AT_HWCAP's bits, Linux's, with its names for them */
static const struct { const char *name; uint8_t word, bit; } caps[] = {
    [0] = { "cpucfg", 0, 32 }, [1] = { "lam", 2, 22 }, [2] = { "ual", 1, 20 }, [3] = { "fpu", 2, 0 },
    [4] = { "lsx", 2, 6 }, [5] = { "lasx", 2, 7 }, [6] = { "crc32", 1, 25 }, [7] = { "complex", 2, 8 },
    [8] = { "crypto", 2, 9 },
};
#define NCAP ((int)(sizeof caps / sizeof caps[0]))

void cpuinfo_init(void)
{
    uint32_t c = cpucfg(2);
    cpu_vectors = !(c & 1 << 6) ? 1 : !(c & 1 << 7) ? 2 : 3;
    kprintf("rainyday: CPU %#x, vectors: %s\n", cpucfg(0), cpu_vectors == 3 ? "LSX, LASX" : cpu_vectors == 2 ? "LSX" : "none");
}

uint64_t arch_hwcap(void)
{
    uint64_t h = 1;
    for (int i = 1; i < NCAP; i++)
        if (cpucfg(caps[i].word) >> caps[i].bit & 1)
            h |= 1UL << i;
    return h;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    uint64_t base, hz = 0, h = arch_hwcap();
    clock_base(&base, &hz);
    APPEND("system type\t\t: generic-loongson-machine\n\n");
    for (int c = 0; c < MAXCPU; c++) {  /* (the CPUs taken as alike) */
        if (!cpus[c].online)
            continue;
        APPEND("processor\t\t: %d\ncore\t\t\t: %llu\nCPU Family\t\t: Loongson-64bit\nCPU Revision\t\t: 0x%02x\n",
               c, (unsigned long long)cpus[c].id, cpucfg(0) & 0xFF);
        APPEND("CPU MHz\t\t\t: %llu.%02llu\n", (unsigned long long)hz / 1000000, (unsigned long long)hz / 10000 % 100);
        APPEND("Address Sizes\t\t: %u bits physical, %u bits virtual\n", (cpucfg(1) >> 4 & 0xFF) + 1, (cpucfg(1) >> 12 & 0xFF) + 1);
        APPEND("ISA\t\t\t: loongarch64\nFeatures\t\t:");
        for (int i = 0; i < NCAP; i++)
            if (h >> i & 1)
                APPEND(" %s", caps[i].name);
        APPEND("\n\n");
    }
    return len < (long)n ? len : (long)n;
}

int arch_random_word(uint64_t *v)
{
    (void)v;
    return 0;
}

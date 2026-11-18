/* Rainyday Xtensa (ESP32-S3): /proc/cpuinfo, the hardware random number
   generator. */
#include <stdint.h>
#include <stddef.h>
#include "asm/io.h"
#include "asm/smp.h"
#include "../../kprintf.h"

#define RNG_DATA        0x6003507Cu     /* WDEV_RND_REG: true randomness while the RF or the SAR ADC runs */

/* one 64-bit word from the RNG (its entropy is weakest with the radio off;
   random.c mixes it with interrupt timing) */
int arch_random_word(uint64_t *v)
{
    uint32_t hi = readl(REG(RNG_DATA)), lo = readl(REG(RNG_DATA));
    *v = ((uint64_t)hi << 32) | lo;
    return 1;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_cpuinfo(char *buf, size_t n)
{
    long len = 0;
    for (int c = 0; c < MAXCPU; c++) {
        if (!cpus[c].online)
            continue;
        APPEND("processor\t: %d\nvendor_id\t: Espressif\nmodel name\t: ESP32-S3 (Xtensa LX7)\n"
               "core ISA\t: windowed ABI, zero-overhead loops, S32C1I, single-precision FPU\n\n", c);
    }
    return len;
}

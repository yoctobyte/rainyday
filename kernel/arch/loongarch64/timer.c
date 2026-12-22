/* Rainyday loongarch64: the stable counter, which all CPUs read alike, at the
   rate CPUCFG gives, and each CPU's timer, which counts down at the same
   rate. The tick over them is arch/common/timer.c. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "asm/trap.h"
#include "loongarch.h"

uint64_t cycles(void)
{
    uint64_t t;
    __asm__ volatile ("dbar 0\n\trdtime.d %0, $zero" : "=r"(t) : : "memory");
    return t;
}

void arch_init_clock(void)
{
    uint64_t hz = cpucfg(4), f = cpucfg(5), div = f >> 16;
    clock_start(div ? hz * (f & 0xFFFF) / div : 0, "the stable counter");
}

void timer_set(uint64_t at)
{
    uint64_t now = cycles(), left = at > now ? at - now : 0;
    if (left > 1UL << 40)
        left = 1UL << 40;
    csr_write(CSR_TCFG, ((left + 7) & ~3UL) | 1);       /* (in fours, one at least; once) */
}

void timer_cpu_setup(void)
{
    csr_write(CSR_TICLR, 1);
    csr_write(CSR_ECFG, csr_read(CSR_ECFG) | 1 << IRQ_TIMER);
}

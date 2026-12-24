/* Rainyday riscv64: the time CSR, which all CPUs read alike, at the rate the
   device tree gives, and each CPU's timer: stimecmp where the CPU has it
   (Sstc), else the firmware's (SBI TIME). The tick over it is
   arch/common/timer.c. */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/setup.h"
#include "asm/trap.h"
#include "../../lib/fdt.h"
#include "riscv.h"

uint64_t cycles(void)
{
    uint64_t t;
#if __riscv_xlen == 64
    __asm__ volatile ("fence ir, ir\n\trdtime %0" : "=r"(t) : : "memory");
#else
    uint32_t lo, hi, again;
    do
        __asm__ volatile ("fence ir, ir\n\trdtimeh %0\n\trdtime %1\n\trdtimeh %2" : "=r"(hi), "=r"(lo), "=r"(again) : : "memory");
    while (hi != again);
    t = (uint64_t)hi << 32 | lo;
#endif
    return t;
}

void arch_init_clock(void)
{
    clock_start(fdt_u32(fdt_path("/cpus"), "timebase-frequency", 0),
                has_sstc ? "the time CSR (Sstc)" : "the time CSR (the firmware's timer)");
}

void timer_set(uint64_t at)
{
#if __riscv_xlen == 64
    if (has_sstc)
        csr_write(0x14D, at);           /* stimecmp */
    else
        sbi(SBI_TIME, 0, at, 0, 0, 0);
#else
    if (has_sstc) {                     /* (in halves: never a time that has come meanwhile) */
        csr_write(0x15D, ~0u);          /* stimecmph */
        csr_write(0x14D, at);
        csr_write(0x15D, at >> 32);
    } else {
        sbi(SBI_TIME, 0, (reg_t)at, (reg_t)(at >> 32), 0, 0);
    }
#endif
}

void timer_cpu_setup(void)
{
    csr_set(sie, 1 << IRQ_TIMER);
}

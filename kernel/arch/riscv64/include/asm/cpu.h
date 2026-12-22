/* Rainyday riscv64: the CPU operations the portable code uses. The kernel
   runs with interrupts masked (sstatus.SIE); only an idle CPU takes them. */
#ifndef RAINYDAY_ASM_CPU_H
#define RAINYDAY_ASM_CPU_H

#include <stdint.h>
#include <stddef.h>

static inline int arch_crc32c(uint32_t *crc, const void *p, size_t n)
{
    (void)crc; (void)p; (void)n;
    return 0;
}

static inline void irq_enable_and_halt(void)  /* wait for an interrupt, then mask again */
{
    /* WFI ends for a pending interrupt even while it is masked, so one
       that comes before it is not slept over; unmasked after, it is taken */
    __asm__ volatile ("fence\n\twfi\n\tcsrsi sstatus, 2\n\tcsrci sstatus, 2" : : : "memory");
}

/* in a busy-wait loop: tell the CPU (PAUSE, a hint any CPU takes as a FENCE) */
static inline void cpu_relax(void)
{
    __asm__ volatile (".4byte 0x0100000f" : : : "memory");
}

#endif

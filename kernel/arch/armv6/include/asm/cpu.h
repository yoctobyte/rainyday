/* Rainyday armv6: the CPU operations the portable code uses. The kernel runs
   with interrupts masked (CPSR.I); only an idle CPU takes them. */
#ifndef RAINYDAY_ASM_CPU_H
#define RAINYDAY_ASM_CPU_H

#include <stdint.h>
#include <stddef.h>
#include "asm/barrier.h"

static inline int arch_crc32c(uint32_t *crc, const void *p, size_t n)
{
    (void)crc; (void)p; (void)n;
    return 0;
}

static inline void irq_enable_and_halt(void)  /* wait for an interrupt, then mask again */
{
    cpu_wait();                         /* (as arm's: it ends for a masked one too, taken right after) */
    __asm__ volatile ("cpsie i\n\tnop\n\tnop\n\tcpsid i" : : : "memory");
}

static inline void cpu_relax(void)
{
    __asm__ volatile ("" : : : "memory");
}

#endif

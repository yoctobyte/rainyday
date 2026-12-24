/* Rainyday s390x: the CPU operations the portable code uses. The kernel runs
   with interruptions masked (the PSW); only an idle CPU takes them. */
#ifndef RAINYDAY_ASM_CPU_H
#define RAINYDAY_ASM_CPU_H

#include <stdint.h>
#include <stddef.h>

static inline int arch_crc32c(uint32_t *crc, const void *p, size_t n)
{
    (void)crc; (void)p; (void)n;
    return 0;
}

void irq_enable_and_halt(void);         /* wait for an interruption, then mask again (entry.S) */

static inline void cpu_relax(void)      /* in a busy-wait loop: the rest of the time slice to the hypervisor */
{
    __asm__ volatile ("diag %%r0, %%r0, 0x44" : : : "memory");
}

#endif

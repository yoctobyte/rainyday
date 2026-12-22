/* Rainyday aarch64: the CPU operations the portable code uses. The kernel
   runs with interrupts masked (PSTATE.I); only an idle CPU takes them. */
#ifndef RAINYDAY_ASM_CPU_H
#define RAINYDAY_ASM_CPU_H

#include <stdint.h>
#include <stddef.h>

/* (the CRC32 instructions: not used yet; lib/crc32c.c's tables) */
static inline int arch_crc32c(uint32_t *crc, const void *p, size_t n)
{
    (void)crc; (void)p; (void)n;
    return 0;
}

static inline void irq_enable_and_halt(void)  /* wait for an interrupt, then mask again */
{
    /* WFI ends for a pending interrupt even while it is masked, so one
       that comes before it is not slept over; unmasked after, it is taken */
    __asm__ volatile ("dsb sy\n\twfi\n\tmsr daifclr, #2\n\tisb\n\tmsr daifset, #2" : : : "memory");
}

/* in a busy-wait loop: tell the CPU (and keep the compiler re-reading) */
static inline void cpu_relax(void)
{
    __asm__ volatile ("yield" : : : "memory");
}

#endif

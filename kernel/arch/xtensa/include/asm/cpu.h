/* Rainyday Xtensa: the CPU operations the portable code uses. Interrupts are
   masked by raising PS.INTLEVEL; the kernel runs at level 0 or with
   them masked to XCHAL_EXCM_LEVEL (3: the levels C handlers serve). */
#ifndef RAINYDAY_ASM_CPU_H
#define RAINYDAY_ASM_CPU_H

#include <stdint.h>
#include <stddef.h>

/* no crc32c instruction: lib/crc32c.c's tables */
static inline int arch_crc32c(uint32_t *crc, const void *p, size_t n)
{
    (void)crc; (void)p; (void)n;
    return 0;
}

#define IRQ_MASK_LEVEL 3                /* the highest level the kernel's handlers serve */

static inline void irq_enable_and_halt(void)  /* wait for an interrupt, then mask again */
{
    __asm__ volatile ("waiti 0\n\trsil a2, 3" : : : "a2", "memory");
}

/* in a busy-wait loop: keep the compiler re-reading */
static inline void cpu_relax(void)
{
    __asm__ volatile ("" : : : "memory");
}

static inline uint32_t irq_save(void)   /* mask; returns the PS to give irq_restore */
{
    uint32_t ps;
    __asm__ volatile ("rsil %0, 3" : "=a"(ps) : : "memory");
    return ps;
}

static inline void irq_restore(uint32_t ps)
{
    __asm__ volatile ("wsr.ps %0\n\trsync" : : "a"(ps) : "memory");
}

#endif

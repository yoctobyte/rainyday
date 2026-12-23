/* Rainyday i686: the CPU operations the portable code uses. */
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
    __asm__ volatile ("sti\n\thlt\n\tcli" : : : "memory");
}

/* in a busy-wait loop: tell the CPU (and keep the compiler re-reading) */
static inline void cpu_relax(void)
{
    __asm__ volatile ("pause" : : : "memory");
}

#endif

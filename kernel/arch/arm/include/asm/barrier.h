/* Rainyday arm: memory ordering, with Linux's names (see the x86-64 file
   for what each promises). As aarch64's; ARMv7 has no barrier for loads
   alone. */
#ifndef RAINYDAY_ASM_BARRIER_H
#define RAINYDAY_ASM_BARRIER_H

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static inline void dma_wmb(void) { __asm__ volatile ("dmb oshst" : : : "memory"); }
static inline void dma_rmb(void) { __asm__ volatile ("dmb osh" : : : "memory"); }

static inline void cpu_wait(void) { __asm__ volatile ("wfi" : : : "memory"); }       /* for an interrupt, masked or not */

#endif

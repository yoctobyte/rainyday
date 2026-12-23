/* Rainyday armv6: memory ordering, with Linux's names; the barriers are CP15
   operations before ARMv7. */
#ifndef RAINYDAY_ASM_BARRIER_H
#define RAINYDAY_ASM_BARRIER_H

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static inline void dma_wmb(void) { __asm__ volatile ("mcr p15, 0, %0, c7, c10, 5" : : "r"(0) : "memory"); }    /* DMB */
static inline void dma_rmb(void) { dma_wmb(); }
static inline void cpu_wait(void)       /* for an interrupt, masked or not (WFI the instruction does nothing on an ARM1176) */
{
    __asm__ volatile ("mcr p15, 0, %0, c7, c10, 4\n\tmcr p15, 0, %0, c7, c0, 4" : : "r"(0) : "memory");
}

#endif

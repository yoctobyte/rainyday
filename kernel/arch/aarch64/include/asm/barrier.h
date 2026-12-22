/* Rainyday aarch64: memory ordering, with Linux's names (see the x86-64
   file for what each promises). Ordinary memory is weakly ordered here, so
   the dma_ ones are fences (outer shareable: devices are in it). */
#ifndef RAINYDAY_ASM_BARRIER_H
#define RAINYDAY_ASM_BARRIER_H

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static inline void dma_wmb(void) { __asm__ volatile ("dmb oshst" : : : "memory"); }
static inline void dma_rmb(void) { __asm__ volatile ("dmb oshld" : : : "memory"); }

#endif

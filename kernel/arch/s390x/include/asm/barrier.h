/* Rainyday s390x: memory ordering, with Linux's names (see the x86-64 file
   for what each promises). Only a load may pass an earlier store. */
#ifndef RAINYDAY_ASM_BARRIER_H
#define RAINYDAY_ASM_BARRIER_H

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static inline void dma_wmb(void) { __asm__ volatile ("bcr 14, %%r0" : : : "memory"); }
static inline void dma_rmb(void) { __asm__ volatile ("bcr 14, %%r0" : : : "memory"); }

#endif

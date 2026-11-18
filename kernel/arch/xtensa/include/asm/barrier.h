/* Rainyday Xtensa: memory ordering, with Linux's names (see the x86-64 file
   for what each promises). MEMW orders every load and store before it
   against every one after it, which covers both directions. */
#ifndef RAINYDAY_ASM_BARRIER_H
#define RAINYDAY_ASM_BARRIER_H

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static inline void dma_wmb(void) { __asm__ volatile ("memw" : : : "memory"); }
static inline void dma_rmb(void) { __asm__ volatile ("memw" : : : "memory"); }

#endif

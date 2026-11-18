/* Rainyday x86-64: memory ordering, with Linux's names.
   barrier()  the compiler keeps memory accesses on their side
   dma_wmb()  stores to memory a device reads (rings, descriptors) are
              visible before the stores after it (the index or doorbell
              that hands them over)
   dma_rmb()  after seeing a device's index or status, loads of the
              entries it covers see what the device wrote
   x86 orders stores with stores and loads with loads for ordinary
   memory, so the dma_ ones need only the compiler barrier here; other
   arches need fences. A full fence (mb, x86's mfence) comes when
   something needs it. */
#ifndef RAINYDAY_ASM_BARRIER_H
#define RAINYDAY_ASM_BARRIER_H

static inline void barrier(void)
{
    __asm__ volatile ("" : : : "memory");
}

static inline void dma_wmb(void) { barrier(); }
static inline void dma_rmb(void) { barrier(); }

#endif

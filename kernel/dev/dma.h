/* Rainyday: the bus address a device is given for kernel memory it reads or
   writes (DMA). The kernel's own drivers use memory in the kernel image
   or the direct map, and their devices see physical addresses (with an
   IOMMU, the kernel's devices stay in a pass-through domain). Drivers
   call this rather than computing physical addresses themselves, so the
   rule lives in one place. */
#ifndef RAINYDAY_DEV_DMA_H
#define RAINYDAY_DEV_DMA_H

#include <stdint.h>
#include "../mm.h"

static inline uint64_t dma_addr(const void *p)
{
    uint64_t v = (unsigned long)p;
    return v >= KERNEL_VMA ? image_phys(p) : V2P(p);
}

#endif

/* Rainyday riscv64: a page table entry of an IOMMU's domain (iommu.c: the
   CPU's own format, Sv39 or Sv48), for arch/common/iommu.c. */
#ifndef RAINYDAY_ASM_IOPTE_H
#define RAINYDAY_ASM_IOPTE_H

#include <stdint.h>

#define IOPTE_THERE(e) ((e) & 1)
#define IOPTE_PA(e)    (((e) >> 10 & 0xFFFFFFFFFFFUL) << 12)
static inline uint64_t iopte_table(uint64_t pa) { return pa >> 12 << 10 | 1; }
/* V R W U A D: a device's accesses are a user's, and nobody sets A and D
   (device: the platform's memory types hold) */
static inline uint64_t iopte_page(uint64_t pa, int write, int device)
{
    (void)device;
    return pa >> 12 << 10 | 0xD3 | (write ? 4 : 0);
}

#endif

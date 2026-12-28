/* Rainyday aarch64: a page table entry of an IOMMU's domain (smmu.c: stage 1,
   4 KiB pages), for arch/common/iommu.c. */
#ifndef RAINYDAY_ASM_IOPTE_H
#define RAINYDAY_ASM_IOPTE_H

#include <stdint.h>

#define IOPTE_THERE(e) ((e) & 1)
#define IOPTE_PA(e)    ((e) & 0x0000FFFFFFFFF000UL)
static inline uint64_t iopte_table(uint64_t pa) { return pa | 3; }
/* for programs' and the device's own accesses alike, used before, one
   space's, not to be run; device: a register's page (attribute 1), else memory
   (write-back, shared) */
static inline uint64_t iopte_page(uint64_t pa, int write, int device)
{
    return pa | 3 | 1UL << 6 | 1UL << 10 | 1UL << 11 | 3UL << 53 | (write ? 0 : 1UL << 7) | (device ? 1UL << 2 : 3UL << 8);
}

#endif

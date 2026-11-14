/* Gibux: physical frames and page tables. */
#ifndef GIBUX_MM_H
#define GIBUX_MM_H

#include <stdint.h>
#include "arch/x86_64/layout.h"

#define PAGE_SIZE   4096UL
#define PAGE_ROUND_DOWN(a) ((a) & ~(PAGE_SIZE - 1))
#define PAGE_ROUND_UP(a)   (((a) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))

#define P2V(pa) ((void *)((uint64_t)(pa) + DIRECT_MAP))
#define V2P(va) ((uint64_t)(va) - DIRECT_MAP)
/* the physical address of something in the kernel image (its data and
   bss: physically contiguous, for devices' DMA) */
static inline uint64_t image_phys(const void *p)
{
    return (uint64_t)p - KERNEL_VMA;
}

/* page-table entry bits */
#define PTE_P   (1UL << 0)
#define PTE_W   (1UL << 1)
#define PTE_U   (1UL << 2)
#define PTE_PWT (1UL << 3)
#define PTE_PCD (1UL << 4)
#define PTE_PS  (1UL << 7)
#define PTE_NX  (1UL << 63)
#define PTE_ADDR(e) ((e) & 0x000FFFFFFFFFF000UL)

/* Physical frames. pmm_init is given the first free physical address (past
   the kernel) and takes the RAM above it from the memory map, up to the
   direct map's end, but for the modules (pmm_release gives them later). */
void pmm_init(uint64_t first_free);             /* the RAM in boot.mmap */
uint64_t frame_alloc(void);            /* a zeroed 4 KiB frame, or 0 */
void frame_free(uint64_t pa);           /* drop one user; freed with the last */
void frame_ref(uint64_t pa);            /* one more user */
int frame_refs(uint64_t pa);
uint64_t frames_free(void);
uint64_t frames_total(void);
void pmm_release(uint64_t lo, uint64_t hi);   /* hand [lo, hi) to the allocator (the initramfs, once unpacked) */

/* Address spaces: a PML4 (physical). The kernel half (entries 256..511) is
   shared by every address space. */
uint64_t vm_kernel_pml4(void);
void vm_init(void);                     /* drop the boot identity map, set up vmalloc */
uint64_t vm_create(void);               /* a new address space, kernel half only */
int vm_map(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags);
uint64_t vm_lookup(uint64_t pml4, uint64_t va);   /* the frame mapped at va, or 0 */
uint64_t vm_next(uint64_t pml4, uint64_t va, uint64_t end);   /* the next mapped page, or end */
uint64_t vm_unmap(uint64_t pml4, uint64_t va);    /* unmap va; returns its frame, or 0 */
int vm_protect(uint64_t pml4, uint64_t va, uint64_t flags);   /* a present page's new flags */
uint64_t vm_entry(uint64_t pml4, uint64_t va);  /* the page table entry, or 0 */
void vm_destroy(uint64_t pml4);                   /* free the user half and the PML4 */
void vm_switch(uint64_t pml4);
extern uint64_t page_tables;            /* frames holding page tables */
/* A device's registers at [pa, pa + size): in the direct map when they
   are inside it, else mapped uncached at IOMAP_BASE (for good). 0: no room. */
void *ioremap(uint64_t pa, uint64_t size);

#endif

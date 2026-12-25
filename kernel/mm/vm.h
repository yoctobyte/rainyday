/* Rainyday: the page tables, as the MMU unit (mm/uvm.c, mm/vmalloc.c) and the
   arch (arch/<arch>/vm.c) use them. Nothing else includes this: the rest
   of the kernel asks through uvm_* (proc.h) and kpages_* (mm.h);
   mm/invariants.c reads them. */
#ifndef RAINYDAY_MM_VM_H
#define RAINYDAY_MM_VM_H

#include <stdint.h>
#include "../mm.h"

/* page-table entry bits */
#define PTE_P   (1ULL << 0)
#define PTE_W   (1ULL << 1)
#define PTE_U   (1ULL << 2)
#define PTE_PWT (1ULL << 3)
#define PTE_PCD (1ULL << 4)
#define PTE_PS  (1ULL << 7)
#define PTE_NX  (1ULL << 63)
#define PTE_ADDR(e) ((e) & 0x000FFFFFFFFFF000ULL)
/* the PAT (arch/x86_64/cpu.c, as Linux sets it): PWT alone is entry 1,
   write-combining; PCD|PWT is entry 3, uncached. Without a PAT, entry 1 is
   write-through, so write-combining falls back to uncached. */
extern int pat_wc;
static inline uint64_t pte_device(int wc) { return wc && pat_wc ? PTE_PWT : PTE_PCD | PTE_PWT; }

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
/* the kernel wrote n bytes of code at pa, in a page some program has mapped
   to run: seen by its instruction fetches from here (x86: always so) */
void vm_code_written(uint64_t pa, uint64_t n);
/* shootdowns in batches (arch/x86_64/vm.c): changes between begin and end
   reach the other CPUs once, at the end; frames unmapped meanwhile are
   freed with frame_free_flushed, after that */
void tlb_defer_begin(void);
void tlb_defer_end(void);
void tlb_defer_now(void);
void frame_free_flushed(uint64_t pa);
void frames_free_huge_flushed(uint64_t pa);     /* a huge page's 512, the same way */
uint64_t vm_entry(uint64_t pml4, uint64_t va);  /* the page table entry, or 0 */
/* swapped-out pages (mm/swap.c): a non-present entry holding a number;
   an arch without them has uvm.c's defaults (no swap there) */
int vm_set_soft(uint64_t pml4, uint64_t va, uint64_t val);     /* val 0: cleared; -1: no table, or a page there */
uint64_t vm_get_soft(uint64_t pml4, uint64_t va);              /* 0: none */
uint64_t vm_next_soft(uint64_t pml4, uint64_t va, uint64_t end);  /* the next such entry, or end */
int vm_young(uint64_t pml4, uint64_t va);                      /* accessed since asked (and cleared) */
void vm_used(uint64_t pml4, uint64_t va);                      /* a fault found the page there: young again, where the CPU does not note it itself */
/* 2 MiB pages (ticket 0107; vm.c): a huge page at va of the 512 frames from
   pa (both 2 MiB aligned; each frame's reference held as if mapped alone):
   0, -1 if the slot has pages or no memory; split back into 4 KiB pages by
   any change to one of them */
#define HUGE_SIZE (2UL << 20)
int vm_map_huge(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags);
int vm_is_huge(uint64_t pml4, uint64_t va);
uint64_t vm_unmap_huge(uint64_t pml4, uint64_t va);     /* the whole 2 MiB; its first frame, or 0 */
void vm_destroy(uint64_t pml4);                   /* free the user half and the PML4 */
void vm_switch(uint64_t pml4);
extern int nx_supported;                /* the CPU has the no-execute bit (vm_map and vm_protect drop it otherwise) */

#endif

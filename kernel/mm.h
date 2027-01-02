/* Rainyday: physical frames, the kernel's own pages, device registers. The
   page tables are the MMU unit's (mm/vm.h). */
#ifndef RAINYDAY_MM_H
#define RAINYDAY_MM_H

#include <stdint.h>
#include "asm/layout.h"
#include "config.h"

#define PAGE_SIZE   4096UL
#define PAGE_ROUND_DOWN(a) ((a) & ~(PAGE_SIZE - 1ULL))         /* (ULL: a physical address may be wider than a word) */
#define PAGE_ROUND_UP(a)   (((a) + PAGE_SIZE - 1ULL) & ~(PAGE_SIZE - 1ULL))

/* Where a way of the data cache is larger than a page and looked up by
   virtual address (some MIPS), a page's lines lie in another place of it for
   addresses that differ in the bits between: its colour. Two mappings of a
   frame must have the same one or each sees its own copy, so a frame is only
   ever mapped at addresses of its own colour: the direct map's. colour_mask:
   those bits, as page numbers (0: a page has one place). */
#ifdef ARCH_PAGE_COLOURS                /* (asm/layout.h: at most so many, a power of two) */
extern uint32_t colour_mask;            /* set before pmm_init */
#else
#define ARCH_PAGE_COLOURS 1
#define colour_mask 0u
#endif
static inline int same_colour(uint64_t a, uint64_t b)
{
    return !((a ^ b) / PAGE_SIZE & colour_mask);
}

#define P2V(pa) ((void *)(unsigned long)((uint64_t)(pa) + DIRECT_MAP))
#define V2P(va) ((uint64_t)(unsigned long)(va) - DIRECT_MAP)
/* the physical address of something in the kernel image (its data and
   bss: physically contiguous, for devices' DMA) */
#ifdef ARCH_KERNEL_DELTA
extern uint64_t kernel_delta;           /* where the image is less where it was linked (boot.S) */
#else
#define kernel_delta 0
#endif
static inline uint64_t image_phys(const void *p)
{
    return (uint64_t)(unsigned long)p - KERNEL_VMA + kernel_delta;
}

/* Physical frames. pmm_init is given the first free physical address (past
   the kernel) and takes the RAM above it from the memory map, up to its
   end (growing the direct map: ARCH_DIRECT_MAP_GROWS), but for the
   modules (pmm_release gives them later). */
void pmm_init(uint64_t first_free);             /* the RAM in boot.mmap */
uint64_t frame_alloc(void);            /* a zeroed 4 KiB frame, or 0 */
uint64_t frame_alloc_user(uint64_t va);  /* the same for a program's own page: 0 also where only the kernel's reserve is left */
uint64_t frame_alloc_at(uint64_t va);   /* the same, of the colour of va (a file's page: its offset) */
uint64_t frames_alloc_contig(uint64_t n, uint64_t align);  /* n in a row, zeroed; 0: none */
/* the huge page's size, and the frame allocator's block's: what an entry a
   level up maps (2 MiB; riscv32: 4) */
#ifndef ARCH_HUGE_SHIFT
#define ARCH_HUGE_SHIFT 21
#endif
#define HUGE_SIZE (1UL << ARCH_HUGE_SHIFT)
uint64_t frame_alloc_huge(void);        /* a whole free block of HUGE_SIZE, aligned, zeroed, each frame with one user; 0: none whole */
void frames_free_huge(uint64_t pa);     /* a huge page's frames each a user fewer (whole: to the pool at once) */
uint64_t frames_huge_free(void);        /* whole free blocks */
void frame_free(uint64_t pa);           /* drop one user; freed with the last */
extern int zero_watch_on;                /* zerowatch: the zero page watched (mm/uvm.c; the flag mm/pmm.c's, as it is set without MMU too) */
#ifdef CONFIG_MMU
void zero_watch(const char *where, long nr);
#else
static inline void zero_watch(const char *where, long nr) { (void)where; (void)nr; }   /* (no zero page) */
#endif
extern uint64_t frame_kept;             /* never freed: the zero page (a free too many is said) */
void frame_ref(uint64_t pa);            /* one more user */
int frame_adopt(uint64_t pa);           /* a boot module's RAM page taken as allocated (one user); -1: not RAM */
int frame_refs(uint64_t pa);
void frame_pin(uint64_t pa);            /* one more user, a device's (DMA): kept from copy on write */
void frame_unpin(uint64_t pa);          /* that user gone */
int frame_pins(uint64_t pa);
void frame_own(uint64_t pa, uint16_t owner);    /* whose it is counted as until its last user goes (memcg.c; without it: nobody's) */
uint16_t frame_owner(uint64_t pa);
int frame_is_ram(uint64_t pa);          /* memory the allocator manages (else ROM, devices) */
uint64_t frames_free(void);
extern uint64_t frames_low;              /* below it the page cache gives back (0: no keeper) */
void ext2_cache_low(void);              /* (its keeper woken: ext2.c) */
/* an arch whose direct map grows (ARCH_DIRECT_MAP_GROWS) maps RAM up to
   top and says how far it reaches; its tables come from pmm_early_alloc */
uint64_t arch_direct_map(uint64_t top);
void *pmm_early_alloc(uint64_t bytes);          /* zeroed, mapped, never freed */
/* no MMU: the arch's other memory (PSRAM) and how code is run (mm/nommu*.c) */
uint32_t arch_bulk_alloc(uint32_t bytes);       /* zeroed, at its data address; 0: none */
uint32_t arch_bulk_alloc_aligned(uint32_t bytes, uint32_t align);   /* the same, at a multiple of align */
int arch_bulk_free(uint32_t va, uint32_t bytes); /* 1: it was that memory */
uint16_t *arch_bulk_refs(uint32_t pa);          /* a bulk page's users (frame_alloc's), or 0: not bulk */
uint32_t arch_bulk_free_bytes(void);
uint32_t arch_bulk_total_bytes(void);
uint32_t arch_code_addr(uint32_t va);           /* where code written at va runs */
void arch_code_sync(uint32_t va, uint32_t len); /* written there: now run it */
uint64_t frames_total(void);
int frame_in_image(uint64_t pa);        /* hibernation: kept in an image (used, or RAM not the allocator's) */
void pmm_rebuild(int (*skip)(uint64_t pa));   /* the free list again from the users counts, but skip's frames */
/* the allocator's own invariants (the invariants unit's): the free list
   and the frames without users are the same frames, each once; pins never
   above users. 0, or what broke. walk: the list itself too (slow) */
const char *pmm_audit(int walk);
int64_t frame_index(uint64_t pa);       /* a RAM frame's number (0..frames_indexed()-1), or -1 */
uint64_t frames_indexed(void);
void pmm_release(uint64_t lo, uint64_t hi);   /* hand [lo, hi) to the allocator (the initramfs, once unpacked) */

/* Pages of their own for large kernel blocks (kmalloc's): with an MMU
   mapped in the vmalloc area (mm/vmalloc.c). */
void *kpages_alloc(uint64_t pages);     /* 0: no memory or no room */
void kpages_free(void *p, uint64_t pages);
int kpages_nx(void);                      /* (a self-test) */
void *kpages_map(const uint64_t *pa, uint64_t pages);   /* those frames (one more user each), together */
uint64_t kpages_span(void);             /* the address range used so far */
extern uint64_t huge_pages;             /* programs' 2 MiB pages mapped (ticket 0107; 0 without an MMU) */
extern uint64_t page_tables;            /* frames holding page tables (0 without an MMU) */

/* A device's registers at [pa, pa + size): in the direct map when they
   are inside it, else mapped uncached at IOMAP_BASE (for good). 0: no room. */
void *ioremap(uint64_t pa, uint64_t size);
void *ioremap_wc(uint64_t pa, uint64_t size);    /* the same for a framebuffer: writes may be combined, any address read or written */

#endif

/* Rainyday: page tables of 512 entries a level (or 1024 of 32 bits) over 4 KiB pages, for the
   arches of arch/common/common.h; how many levels, and what an entry looks
   like, says the arch's pt.h.

   mm/vm.h's PTE_ flags are the interface, as on x86-64: they are made into
   entries (pt_leaf) and back (pt_flags), and nothing outside sees one.

   An entry made where there was none needs only be seen (tlb_made); a
   change is taken out of every CPU's TLB (tlb_inval, tlb_wait). A valid
   entry is never replaced by another translation but through an invalid
   one (ARM's break-before-make; it does no harm elsewhere). */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../lib/string.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "asm/smp.h"
#include "common.h"
#include "pt.h"

#ifndef PT_BITS
#define PT_BITS 9                       /* of an address, a level */
#define PT_PD_SHIFT 21                  /* the level above the last; of HUGE_SIZE, or there are no huge pages */
#endif
#define PT_N (1 << PT_BITS)

#ifndef PT_KERNEL_LOW
#define PT_KERNEL_LOW DIRECT_MAP        /* where the kernel's addresses begin */
#endif

int nx_supported = 1;

uint64_t vm_kernel_pml4(void)
{
    return image_phys(pt_kernel);
}

/* ---- the TLB ---- */

static int defer_depth, tlb_owed;       /* (below) */

static void tlb_va(uint64_t pml4, uint64_t va)  /* (the wait is put off inside a batch) */
{
    tlb_inval(pml4, va);
    if (defer_depth)
        tlb_owed = 1;
    else
        tlb_wait();
}

static void tlb_va_now(uint64_t pml4, uint64_t va)
{
    tlb_inval(pml4, va);
    tlb_wait();
}

/* ---- instructions ---- */

void vm_code_written(uint64_t pa, uint64_t n)
{
    sync_code(pa & ~63UL, n + (pa & 63));
}

/* ---- the kernel's own maps ---- */

int vm_up;                              /* the frame allocator runs */
#define EARLY_TABLES 40
static uint8_t early_tables[EARLY_TABLES][PAGE_SIZE] __attribute__((aligned(4096)));
static int early_used;

uint64_t page_tables;                   /* frames holding page tables */

static uint64_t table_alloc(void)       /* zeroed; before the allocator runs, from the image */
{
    if (vm_up) {
        uint64_t t = frame_alloc();
        if (t)
            page_tables++;
        return t;
    }
    return early_used < EARLY_TABLES ? image_phys(early_tables[early_used++]) : 0;
}

#ifdef PT_DIRECT_FIXED                  /* (a window of the CPU's: all there from the start) */
void vm_map_ram(void) { }
uint64_t arch_direct_map(uint64_t top) { (void)top; return DIRECT_MAP_SIZE; }
#elif !defined PT_DIRECT_OWN            /* (32 bits: the arch's own vm_map_ram and arch_direct_map) */
/* RAM [lo, hi) into the direct map: whole GiBs as one block, the rest of a
   GiB in 2 MiB ones (a partly covered 2 MiB too: the ends of RAM), so
   that no device register beside RAM gets a cacheable alias. boot.S has
   the GiBs of the image and the tree there already, whole: made finer
   here when they are not all RAM (nothing uses the direct map meanwhile:
   the image runs in its own map, the stack too) */
static uint64_t ram_bits(uint64_t pa)
{
    return pt_leaf(pa, PTE_W | PTE_NX | PTE_PS, 0);
}

static void map_ram(pte_t *pud, uint64_t lo, uint64_t hi)
{
    const uint64_t GB = 1UL << 30, MB2 = 2UL << 20;
    lo &= ~(MB2 - 1);
    hi = (hi + MB2 - 1) & ~(MB2 - 1);
    while (lo < hi) {
        uint64_t gb = lo & ~(GB - 1), end = gb + GB < hi ? gb + GB : hi;
        pte_t *e = &pud[(gb >> 30) & 511];
        if (lo == gb && end == gb + GB) {
            *e = ram_bits(gb);
        } else {
            uint64_t t;
            if (pt_is_table(*e)) {
                t = pt_pa(*e);
            } else {
                t = table_alloc();
                if (!t)
                    panic("vm: too many pieces of RAM");
                *e = 0;
                tlb_all();
                *e = pt_table(t);
            }
            tlb_made(vm_kernel_pml4(), DIRECT_MAP + gb);
            pte_t *pmd = (pte_t *)(KERNEL_VMA + (t - kernel_delta));  /* (an early table: in the image) */
            if (vm_up || t < kernel_delta || t >= kernel_delta + (64UL << 20))
                pmd = P2V(t);
            for (uint64_t a = lo; a < end; a += MB2)
                pmd[(a >> 21) & 511] = ram_bits(a);
        }
        lo = end;
    }
    tlb_all();
}

void vm_map_ram(void)
{
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len;
        if (hi > DIRECT_MAP_SIZE)
            hi = DIRECT_MAP_SIZE;
        if (lo < hi)
            map_ram(pt_direct, lo, hi);
    }
}

#ifdef ARCH_DIRECT_MAP_GROWS
/* RAM past the first 512 GiB, its level-1 tables from pmm_early_alloc */
uint64_t arch_direct_map(uint64_t top)
{
    if (top > RAM_SIZE)
        top = RAM_SIZE;
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len;
        if (lo < DIRECT_MAP_SIZE)
            lo = DIRECT_MAP_SIZE;
        if (hi > top)
            hi = top;
        while (lo < hi) {
            uint64_t end = (lo & ~(DIRECT_MAP_SIZE - 1)) + DIRECT_MAP_SIZE;
            pte_t *slot = &pt_kernel[((DIRECT_MAP + lo) >> 39) & 511];
            if (!pt_there(*slot)) {
                *slot = pt_table(V2P(pmm_early_alloc(PAGE_SIZE)));
                tlb_made(vm_kernel_pml4(), DIRECT_MAP + lo);
            }
            map_ram(P2V(pt_pa(*slot)), lo, end < hi ? end : hi);
            lo = end;
        }
    }
    return top > DIRECT_MAP_SIZE ? top : DIRECT_MAP_SIZE;
}

#endif
#endif

int vm_table_fill(pte_t *table, int from, int n)
{
    for (int i = from; i < from + n; i++) {
        uint64_t t = pt_there(table[i]) ? 0 : table_alloc();
        if (t)
            table[i] = pt_table(t);
        else if (!pt_there(table[i]))
            return -1;
    }
    return 0;
}

static uint64_t iomap_next = IOMAP_BASE;      /* (under the big kernel lock, like the rest) */

/* never in the direct map: that is write-back memory, RAM only */
static void *io_map(uint64_t pa, uint64_t size, uint64_t how)
{
    uint64_t first = PAGE_ROUND_DOWN(pa), end = PAGE_ROUND_UP(pa + size);
    uint64_t va = iomap_next;
    if (va + (end - first) > IOMAP_BASE + IOMAP_SIZE)
        return 0;
    for (uint64_t a = first; a < end; a += PAGE_SIZE, va += PAGE_SIZE)
        if (vm_map(vm_kernel_pml4(), va, a, PTE_W | how | PTE_NX) < 0)
            return 0;
    void *r = (void *)(unsigned long)(iomap_next + (pa - first));
    iomap_next = va;
    return r;
}

void *ioremap(uint64_t pa, uint64_t size) { return io_map(pa, size, PTE_PWT | PTE_PCD); }
void *ioremap_wc(uint64_t pa, uint64_t size) { return io_map(pa, size, pte_device(1)); }

/* ---- address spaces ---- */

uint64_t vm_create(void)
{
#ifdef PT_OWN_ROOT                      /* (a top table is no single page: the arch's) */
    uint64_t t = pt_root_alloc();
#else
    uint64_t t = table_alloc();
#endif
    if (t)
        vm_space_new(P2V(t));
    return t;
}

/* ---- transparent huge pages, as on x86-64 (arch/x86_64/vm.c, ticket 0107):
   a block over the frames of a table in a row, each with the reference a page entry
   would hold; split into a table by whatever changes one page of it ---- */
#define HUGE HUGE_SIZE
#define SPLIT_RESERVE 16
static uint64_t split_reserve[SPLIT_RESERVE];
static int nreserve;
uint64_t huge_pages;                    /* blocks in programs' tables (meminfo's AnonHugePages) */

static int reserve_fill(void)
{
    while (nreserve < SPLIT_RESERVE) {
        uint64_t t = frame_alloc();
        if (!t)
            break;
        split_reserve[nreserve++] = t;
    }
    return nreserve;
}

/* a block made a table of pages (the same frames and rights); -1: no
   frame for it. A program on another CPU that touches it in the moment it
   is out faults, waits for the lock and finds it back */
static int split(uint64_t pml4, pte_t *pde, uint64_t va)
{
    uint64_t t = nreserve ? split_reserve[--nreserve] : frame_alloc();
    if (!t)
        return -1;
    page_tables++;
    pte_t e = *pde, *pt = P2V(t);
    for (int i = 0; i < PT_N; i++)
        pt[i] = pt_of_block(e, i);
    *pde = 0;
    tlb_tables(pml4, va & ~(HUGE - 1));
    tlb_wait();
    pt_order();                         /* (the pages before the table) */
    *pde = pt_table(t);
    tlb_made(pml4, va);
    huge_pages--;
    return 0;
}

static int is_user(uint64_t pml4, uint64_t va)
{
    return va < USER_TOP && pml4 != vm_kernel_pml4();
}

/* the level-2 entry for va (tables above made if create); 0: none */
static pte_t *walk_pd(uint64_t pml4, uint64_t va, int create)
{
    if (pml4 == vm_kernel_pml4() ? va < PT_KERNEL_LOW : va >= USER_TOP)
        return 0;                       /* (a program's space: only its half) */
    pte_t *table = pml4 == vm_kernel_pml4() ? pt_kernel : P2V(pml4);
    for (int shift = PT_TOP_SHIFT; shift > PT_PD_SHIFT; shift -= PT_BITS) {
        pte_t *e = &table[(va >> shift) & (PT_N - 1)];
        if (pt_is_block(*e))
            return 0;
        if (!pt_there(*e)) {
            if (!create)
                return 0;
            uint64_t t = table_alloc();
            if (!t)
                return 0;
            pt_order();                 /* (its zeros before it) */
            *e = pt_table(t);
        }
        table = P2V(pt_pa(*e));
    }
    return &table[(va >> PT_PD_SHIFT) & (PT_N - 1)];
}

int vm_map_huge(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    if (PT_PD_SHIFT != ARCH_HUGE_SHIFT || ((va | pa) & (HUGE - 1)) || !is_user(pml4, va))
        return -1;
    if (reserve_fill() < SPLIT_RESERVE / 2)
        return -1;
    pte_t *pde = walk_pd(pml4, va, 1);
    if (!pde || pt_is_block(*pde))
        return -1;
    if (pt_there(*pde)) {
        uint64_t t = pt_pa(*pde);
        pte_t *pt = P2V(t);       /* a table left empty (after munmap): freed */
        for (int i = 0; i < PT_N; i++)
            if (pt[i])
                return -1;
        *pde = 0;
        tlb_tables(pml4, va);
        tlb_wait();
        frame_free(t);
        page_tables--;
    }
    if (!(flags & PTE_NX))
        sync_code(pa, HUGE);
    *pde = pt_leaf(pa, flags | PTE_PS, 1);
    tlb_made(pml4, va);
    huge_pages++;
    return 0;
}

int vm_is_huge(uint64_t pml4, uint64_t va)
{
    pte_t *pde = is_user(pml4, va) ? walk_pd(pml4, va, 0) : 0;
    return pde && pt_is_block(*pde);
}

uint64_t vm_unmap_huge(uint64_t pml4, uint64_t va)
{
    if ((va & (HUGE - 1)) || !vm_is_huge(pml4, va))
        return 0;
    pte_t *pde = walk_pd(pml4, va, 0);
    uint64_t base = pt_pa(*pde);
    *pde = 0;
    huge_pages--;
    tlb_va(pml4, va);
    return base;
}

/* The entry for va at the last level, creating tables on the way if asked.
   A program's huge page is split when splitting (a change to one of its
   pages), else it has no entry (vm_entry reads it itself). */
static pte_t *walk(uint64_t pml4, uint64_t va, int create, int splitting)
{
    pte_t *pde = walk_pd(pml4, va, create);
    if (!pde)
        return 0;
    if (pt_is_block(*pde)) {
        if (!splitting || !is_user(pml4, va))
            return 0;
        if (split(pml4, pde, va) < 0) {
            static int said;
            if (!said++)
                kprintf("vm: no memory to split a huge page (%#lx)\n", (unsigned long)va);
            return 0;
        }
    }
    if (!pt_there(*pde)) {
        if (!create)
            return 0;
        uint64_t t = table_alloc();
        if (!t)
            return 0;
        pt_order();
        *pde = pt_table(t);
    }
    return (pte_t *)P2V(pt_pa(*pde)) + ((va >> 12) & (PT_N - 1));
}

/* the zero page is never writable through a user's map (ticket 0109) */
static uint64_t kept_ro(uint64_t pa, uint64_t flags, const char *how, void *from)
{
    if (pa == frame_kept && pa && (flags & PTE_W) && (flags & PTE_U)) {
        static int said;
        if (!said++)
            kprintf("vm: the zero page made writable by %s (from %p)\n", how, from);
        flags &= ~PTE_W;
    }
    return flags;
}

int vm_map(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    int user = is_user(pml4, va);
    flags = kept_ro(pa, flags, "vm_map", __builtin_return_address(0));
    if (!same_colour(va, pa) && pa != frame_kept && !(flags & (PTE_PCD | PTE_PWT)) && frame_is_ram(pa)) {
        static int said;                /* (a hole in mm.h's rule: the cache may hold the page twice) */
        if (said++ < 8)
            kprintf("vm: frame %#llx mapped at %#llx, of another colour (from %p)\n", (unsigned long long)pa,
                    (unsigned long long)va, __builtin_return_address(0));
    }
    pte_t *e = walk(pml4, va, 1, 1);
    if (!e)
        return -1;
    if (pt_there(*e)) {
        *e = 0;
        tlb_va_now(pml4, va);
    }
    if (user && (flags & PTE_U) && !(flags & (PTE_NX | PTE_PCD)))
        sync_code(pa, PAGE_SIZE);
    *e = pt_leaf(pa, flags & ~PTE_PS, user);
    tlb_made(pml4, va);
    return 0;
}

/* Changes in batches: between tlb_defer_begin and tlb_defer_end the TLBI of
   each change is sent at once and waited for once, at the end; a frame
   taken out meanwhile is freed (frame_free_flushed) only after that. */
#define DEFER_FRAMES 256
#define DEFER_HUGE 64
static int n_frames, n_huge;
static uint64_t defer_frames[DEFER_FRAMES], defer_huge[DEFER_HUGE];

static void defer_flush(void)
{
    if (tlb_owed) {
        tlb_wait();
        tlb_owed = 0;
    }
    for (int i = 0; i < n_frames; i++)
        frame_free(defer_frames[i]);
    n_frames = 0;
    for (int i = 0; i < n_huge; i++)
        frames_free_huge(defer_huge[i]);
    n_huge = 0;
}

void frames_free_huge_flushed(uint64_t pa)
{
    if (!defer_depth) {
        frames_free_huge(pa);
        return;
    }
    if (n_huge == DEFER_HUGE)
        defer_flush();
    defer_huge[n_huge++] = pa;
}

void tlb_defer_begin(void)
{
    defer_depth++;
}

void tlb_defer_end(void)
{
    if (--defer_depth == 0)
        defer_flush();
}

void tlb_defer_now(void)
{
    if (defer_depth)
        defer_flush();
}

void frame_free_flushed(uint64_t pa)
{
    if (!pa)
        return;
    if (!defer_depth) {
        frame_free(pa);
        return;
    }
    if (n_frames == DEFER_FRAMES)
        defer_flush();
    defer_frames[n_frames++] = pa;
}

uint64_t vm_unmap(uint64_t pml4, uint64_t va)
{
    pte_t *e = walk(pml4, va, 0, 1);
    if (!e || !pt_there(*e))
        return 0;
    uint64_t pa = pt_pa(*e);
    *e = 0;
    tlb_va(pml4, va);
    return pa;
}

/* The first entry in [va, end) with a page, or (soft) a swap entry; or end.
   Tables that are not there are stepped over whole, so a sparse range
   costs little. */
static uint64_t next(uint64_t pml4, uint64_t va, uint64_t end, int soft)
{
    va = va & ~0xFFFUL;
    uint64_t stop = end < USER_TOP ? end : USER_TOP;
    while (va < stop) {
        pte_t *table = P2V(pml4);
        int shift = PT_TOP_SHIFT;
        for (; shift > 12; shift -= PT_BITS) {
            pte_t e = table[(va >> shift) & (PT_N - 1)];
            if (pt_is_block(e) && !soft)
                return va;              /* (a huge page: each of its pages is mapped) */
            if (pt_is_block(e) || !pt_is_table(e))
                break;
            table = P2V(pt_pa(e));
        }
        if (shift == 12) {
            pte_t e = table[(va >> 12) & (PT_N - 1)];
            if (soft ? pt_soft_val(e) != 0 : pt_there(e))
                return va;
        }
        uint64_t step = 1UL << shift;
        uint64_t after = (va & ~(step - 1)) + step;
        if (after <= va)
            break;
        va = after;
    }
    return end;
}

uint64_t vm_next(uint64_t pml4, uint64_t va, uint64_t end)
{
    return next(pml4, va, end, 0);
}

/* ---- swapped-out pages (mm/swap.c, ticket 0216): an entry that is not
   valid and holds a swap entry's number (pt.h's pt_soft); no page to
   anything here (pt_there), and in no TLB ---- */

int vm_set_soft(uint64_t pml4, uint64_t va, uint64_t val)
{
    pte_t n = val ? pt_soft(val) : 0;
    if (val && !n)
        return -1;                      /* (no room for so large a number) */
    pte_t *e = walk(pml4, va, val != 0, 0);
    if (!e)
        return val ? -1 : 0;
    if (pt_there(*e))
        return -1;
    *e = n;
    return 0;
}

uint64_t vm_get_soft(uint64_t pml4, uint64_t va)
{
    pte_t *e = walk(pml4, va, 0, 0);
    return e ? pt_soft_val(*e) : 0;
}

uint64_t vm_next_soft(uint64_t pml4, uint64_t va, uint64_t end)
{
    return next(pml4, va, end, 1);
}

/* Used since last asked? Where the CPU does not note it, the asking makes
   the entry one that faults, and the fault (vm_used) makes it whole again.
   What a TLB still has goes on working: the page then only looks unused
   for longer than it is. */
int vm_young(uint64_t pml4, uint64_t va)
{
    pte_t *e = walk(pml4, va, 0, 0);
    return e && pt_there(*e) && pt_young(e);
}

void vm_used(uint64_t pml4, uint64_t va)
{
    pte_t *e = walk(pml4, va, 0, 0);
    if (e && pt_there(*e) && pt_used(e))
        tlb_made(pml4, va);
}

/* The page table entry for va, in mm/vm.h's flags (0: none); a page of a
   huge one as its own entry would be */
uint64_t vm_entry(uint64_t pml4, uint64_t va)
{
    if (vm_is_huge(pml4, va)) {
        uint64_t d = *walk_pd(pml4, va, 0);
        return (pt_flags(d, 1) & ~PTE_PS) + (va & (HUGE - 1) & ~0xFFFUL);
    }
    pte_t *e = walk(pml4, va, 0, 0);
    return e ? pt_flags(*e, is_user(pml4, va)) : 0;
}

uint64_t vm_lookup(uint64_t pml4, uint64_t va)
{
    uint64_t e = vm_entry(pml4, va);
    return e & PTE_P ? PTE_ADDR(e) : 0;
}

/* Change the flags of a present page; 0 when there is none. */
int vm_protect(uint64_t pml4, uint64_t va, uint64_t flags)
{
    int user = is_user(pml4, va);
    pte_t *e = walk(pml4, va, 0, 1);
    if (!e && vm_is_huge(pml4, va)) {
        /* no memory to split it: the whole 2 MiB made no more than both
           allow; a fault after gives the rest back, page by page */
        pte_t *pde = walk_pd(pml4, va, 0);
        uint64_t f = pt_flags(*pde, 1), keep = f & flags & (PTE_W | PTE_U);
        *pde = pt_leaf(PTE_ADDR(f), (f & ~(PTE_W | PTE_U) & ~PTE_ADDR(~0ULL)) | keep | (flags & PTE_NX) | PTE_PS, 1);
        tlb_va(pml4, va);
        return 1;
    }
    if (!e || !pt_there(*e))
        return 0;
    uint64_t pa = pt_pa(*e), was = pt_flags(*e, user);
    flags = kept_ro(pa, flags, "vm_protect", __builtin_return_address(0)) & ~PTE_PS;
    if (user && (flags & PTE_U) && !(flags & (PTE_NX | PTE_PCD)))
        sync_code(pa, PAGE_SIZE);
    if ((was ^ flags) & (PTE_PCD | PTE_PWT)) {  /* (another memory type: not in place) */
        *e = 0;
        tlb_va_now(pml4, va);
    }
    *e = pt_leaf(pa, flags, user);
    tlb_va(pml4, va);
    return 1;
}

/* Free every page and table of a program's space. */
static void free_table(uint64_t table, int shift, int n)
{
    pte_t *t = P2V(table);
    for (int i = 0; i < n; i++) {
        if (!pt_there(t[i]))
            continue;
        if (shift == 12)
            frame_free(pt_pa(t[i]));
        else if (pt_is_block(t[i])) {   /* a huge page: its frames' references */
            frames_free_huge(pt_pa(t[i]));
            huge_pages--;
        } else
            free_table(pt_pa(t[i]), shift - PT_BITS, PT_N);
    }
#ifdef PT_OWN_ROOT
    if (shift == PT_TOP_SHIFT) {
        pt_root_free(table);
        return;
    }
#endif
    frame_free(table);
    page_tables--;
}

void vm_destroy(uint64_t pml4)
{
    if (this_cpu->cr3 == pml4)
        vm_switch(vm_kernel_pml4());
    tlb_release(pml4);
    vm_space_gone(pml4);
    free_table(pml4, PT_TOP_SHIFT, PT_USER_SLOTS);
}

/* Rainyday: 4-level page tables. Kernel half shared, user half per process. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../lib/string.h"
#include "x86.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "asm/smp.h"

extern uint64_t boot_pml4[512];         /* boot.S, in the kernel image */

#define KERNEL_IMAGE_TO_PHYS(va) image_phys(va)

uint64_t vm_kernel_pml4(void)
{
    return KERNEL_IMAGE_TO_PHYS(boot_pml4);
}

static inline void invlpg(uint64_t va)
{
    __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
}

void vm_init(void)
{
    boot_pml4[0] = 0;                   /* the identity map was for boot.S only */
    /* the vmalloc slot's PDPT exists before any address space copies the
       kernel half, so mappings made there later are seen by all of them */
    uint64_t pdpt = frame_alloc();
    if (!pdpt)
        panic("vm_init: out of memory");
    boot_pml4[(VMALLOC_BASE >> 39) & 511] = pdpt | PTE_P | PTE_W;
    uint64_t iopdpt = frame_alloc();        /* (likewise the device slot's) */
    if (!iopdpt)
        panic("vm_init: out of memory");
    boot_pml4[(IOMAP_BASE >> 39) & 511] = iopdpt | PTE_P | PTE_W;
    write_cr3(vm_kernel_pml4());
}

/* The direct map past boot.S's 4 GiB to top (the end of RAM, rounded up
   to 1 GiB): 1 GiB pages where the CPU has them (CPUID 0x80000001 EDX bit
   26), else 2 MiB ones. Before any address space copies the kernel half,
   so its PML4 slots (256 on) are in all of them. */
uint64_t arch_direct_map(uint64_t top)
{
    const uint64_t GB = 1ULL << 30;
    top = (top + GB - 1) & ~(GB - 1);
    if (top > RAM_SIZE)
        top = RAM_SIZE;
    uint32_t r[4];
    cpuid(0x80000000, 0, r);
    int gb_pages = 0;
    if (r[0] >= 0x80000001) {
        cpuid(0x80000001, 0, r);
        gb_pages = (r[3] >> 26) & 1;
    }
    for (uint64_t pa = DIRECT_MAP_SIZE; pa < top; pa += GB) {
        uint64_t va = DIRECT_MAP + pa;
        uint64_t *slot = &boot_pml4[(va >> 39) & 511];
        if (!(*slot & PTE_P))
            *slot = V2P(pmm_early_alloc(PAGE_SIZE)) | PTE_P | PTE_W;
        uint64_t *e = (uint64_t *)P2V(PTE_ADDR(*slot)) + ((va >> 30) & 511);
        if (gb_pages) {
            *e = pa | PTE_P | PTE_W | PTE_PS;
            continue;
        }
        uint64_t *pd = pmm_early_alloc(PAGE_SIZE);
        for (int i = 0; i < 512; i++)
            pd[i] = (pa + ((uint64_t)i << 21)) | PTE_P | PTE_W | PTE_PS;
        *e = V2P(pd) | PTE_P | PTE_W;
    }
    write_cr3(read_cr3());
    return top > DIRECT_MAP_SIZE ? top : DIRECT_MAP_SIZE;
}

uint64_t page_tables;                   /* frames holding page tables (from walk and vm_create) */

static uint64_t iomap_next = IOMAP_BASE;      /* (under the big kernel lock, like the rest) */

void *ioremap(uint64_t pa, uint64_t size)
{
    if (pa + size <= DIRECT_MAP_SIZE)
        return P2V(pa);
    uint64_t first = PAGE_ROUND_DOWN(pa), end = PAGE_ROUND_UP(pa + size);
    uint64_t va = iomap_next;
    void *r = 0;
    if (va + (end - first) <= IOMAP_BASE + IOMAP_SIZE) {
        r = (void *)(va + (pa - first));
        for (uint64_t a = first; a < end; a += PAGE_SIZE, va += PAGE_SIZE)
            if (vm_map(vm_kernel_pml4(), va, a, PTE_W | PTE_PWT | PTE_PCD | PTE_NX) < 0) {
                r = 0;
                break;
            }
        iomap_next = va;
    }
    return r;
}

void vm_switch(uint64_t pml4)
{
    write_cr3(pml4);
    this_cpu->cr3 = pml4;
}

uint64_t vm_create(void)
{
    uint64_t pml4 = frame_alloc();
    if (!pml4)
        return 0;
    page_tables++;
    uint64_t *dst = P2V(pml4);
    for (int i = 256; i < 512; i++)
        dst[i] = boot_pml4[i];
    return pml4;
}

/* The entry for va at the last level, creating tables on the way if asked.
   A program's space: only its user half (the kernel half is shared by all
   and changed only through the kernel's own, ioremap and vmalloc). A large
   page is not a table: no entry (ticket 0019). */
static uint64_t *walk(uint64_t pml4, uint64_t va, int create)
{
    if (va >= USER_TOP && pml4 != vm_kernel_pml4())
        return 0;
    uint64_t *table = P2V(pml4);
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t *e = &table[(va >> shift) & 511];
        if (*e & PTE_PS)
            return 0;
        if (!(*e & PTE_P)) {
            if (!create)
                return 0;
            uint64_t t = frame_alloc();
            if (!t)
                return 0;
            page_tables++;
            /* intermediate levels allow everything; the leaf decides */
            *e = t | PTE_P | PTE_W | PTE_U;
        }
        table = P2V(PTE_ADDR(*e));
    }
    return &table[(va >> 12) & 511];
}

/* the CPU has no-execute (CPUID 0x80000001 EDX bit 20; firmware can hide
   it): cpu.c turns on EFER.NXE. Without it PTE_NX is a reserved bit, which
   faults on every access, so vm_map leaves it out. */
int nx_supported;

void vm_detect_nx(void)
{
    uint32_t r[4];
    cpuid(0x80000000, 0, r);
    if (r[0] >= 0x80000001) {
        cpuid(0x80000001, 0, r);
        nx_supported = (r[3] >> 20) & 1;
    }
}

/* the zero page is never writable through a user's map: one that would
   make it so is refused the write bit, and said once (ticket 0109: some
   path wrote everyone's zero page) */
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
    flags = kept_ro(pa, flags, "vm_map", __builtin_return_address(0));
    if (!nx_supported)
        flags &= ~PTE_NX;
    uint64_t *e = walk(pml4, va, 1);
    if (!e)
        return -1;
    *e = pa | flags | PTE_P;
    return 0;
}

/* Shootdowns in batches. Each change to a page table must reach the other
   CPUs' TLBs (an IPI each, waited for: in a VM a halted CPU may take
   milliseconds to answer). Between tlb_defer_begin and tlb_defer_end the
   changes are noted, and the end asks once per page table. A frame taken
   out meanwhile is freed with frame_free_flushed: only after that ask,
   so no CPU still writes through an old translation into a frame given to
   someone else. Kept in a small list here (the frame may still be shared,
   so not in itself); a full list flushes early. Under the big lock. */
#define DEFER_PML4 4
#define DEFER_FRAMES 256
static int defer_depth, n_pml4, n_frames;
static uint64_t defer_pml4[DEFER_PML4], defer_frames[DEFER_FRAMES];

static void defer_flush(void)
{
    for (int i = 0; i < n_pml4; i++)
        tlb_shoot(defer_pml4[i]);
    n_pml4 = 0;
    for (int i = 0; i < n_frames; i++)
        frame_free(defer_frames[i]);
    n_frames = 0;
}

static void shoot_or_note(uint64_t pml4)
{
    if (!defer_depth) {
        tlb_shoot(pml4);
        return;
    }
    for (int i = 0; i < n_pml4; i++)
        if (defer_pml4[i] == pml4)
            return;
    if (n_pml4 == DEFER_PML4)
        defer_flush();
    defer_pml4[n_pml4++] = pml4;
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

/* now, inside a batch (a page about to be copied must not be written to
   through an old translation after) */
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
    if (pa == frame_kept) {
        /* (the zero page: who frees it, if once too often; ticket 0109) */
        int pending = 0;
        for (int i = 0; i < n_frames; i++)
            pending += defer_frames[i] == pa;
        static int said;
        if (frame_refs(pa) - pending <= 1 && !said++)
            kprintf("vm: the zero page freed once too often (deferred, from %p)\n", __builtin_return_address(0));
    }
    defer_frames[n_frames++] = pa;
}

uint64_t vm_unmap(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0);
    if (!e || !(*e & PTE_P))
        return 0;
    uint64_t pa = PTE_ADDR(*e);
    *e = 0;
    invlpg(va);
    shoot_or_note(pml4);
    return pa;
}

/* The first page in [va, end) that is mapped, or end. Tables that are not
   there are stepped over whole, so a sparse range costs little. */
uint64_t vm_next(uint64_t pml4, uint64_t va, uint64_t end)
{
    va = va & ~0xFFFUL;
    uint64_t stop = end < USER_TOP ? end : USER_TOP;    /* (the user half only, as walk) */
    while (va < stop) {
        uint64_t *table = P2V(pml4);
        int shift = 39;
        for (; shift > 12; shift -= 9) {
            uint64_t e = table[(va >> shift) & 511];
            if (!(e & PTE_P) || (e & PTE_PS))
                break;
            table = P2V(PTE_ADDR(e));
        }
        if (shift == 12 && (table[(va >> 12) & 511] & PTE_P))
            return va;
        uint64_t step = 1UL << shift;
        uint64_t next = (va & ~(step - 1)) + step;
        if (next <= va)
            break;
        va = next;
    }
    return end;
}

/* The page table entry for va (0: none). */
uint64_t vm_entry(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0);
    return e ? *e : 0;
}

/* Change the flags of a present page; 0 when there is none. */
int vm_protect(uint64_t pml4, uint64_t va, uint64_t flags)
{
    uint64_t *e = walk(pml4, va, 0);
    if (!e || !(*e & PTE_P))
        return 0;
    if (!nx_supported)
        flags &= ~PTE_NX;               /* (a reserved bit there: as vm_map) */
    flags = kept_ro(PTE_ADDR(*e), flags, "vm_protect", __builtin_return_address(0));
    *e = PTE_ADDR(*e) | flags | PTE_P;
    invlpg(va);
    shoot_or_note(pml4);
    return 1;
}

/* Free every page and table of the user half (PML4 entries 0..255). */
static void free_table(uint64_t table, int level)
{
    uint64_t *t = P2V(table);
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & PTE_P))
            continue;
        if (level > 1)
            free_table(PTE_ADDR(t[i]), level - 1);
        else
            frame_free(PTE_ADDR(t[i]));
    }
    frame_free(table);
    page_tables--;
}

void vm_destroy(uint64_t pml4)
{
    tlb_release(pml4);
    uint64_t *t = P2V(pml4);
    for (int i = 0; i < 256; i++)
        if (t[i] & PTE_P)
            free_table(PTE_ADDR(t[i]), 3);
    frame_free(pml4);
    page_tables--;
}

uint64_t vm_lookup(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0);
    if (!e || !(*e & PTE_P))
        return 0;
    return PTE_ADDR(*e);
}

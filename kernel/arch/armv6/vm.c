/* Rainyday armv6: page tables of short descriptors (ARMv6's format: DDI 0100,
   B4.7), so arch/common/vm.c does not serve: 32-bit entries, 4096 of a MiB
   each at the top, then tables of 256 pages. The kernel's top table
   (TTBR1) has them all, of which the upper half counts; a program's
   (TTBR0) has 2048: 2 GiB, in 8 KiB. A frame holds the four level-2 tables
   of 4 MiB in a row, given to their four top entries at once. One CPU.

   mm/vm.h's PTE_ flags are the interface, as everywhere; no huge pages.

   A program's pages are in domain 1, shut to the kernel (asm/insn.h). The
   page table walks do not look in the data cache: what is stored there is
   cleaned to memory (put). */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../lib/string.h"
#include "../../kprintf.h"
#include "asm/smp.h"
#include "../arm/arm.h"

extern uint32_t boot_l1[4096], empty_l1[2048];  /* boot.S */

int nx_supported = 1;
int pat_wc = 1;
int vm_up;
uint64_t page_tables, huge_pages;       /* frames holding page tables; no huge ones */

/* ---- entries ---- */

#define L1_KIND     3                   /* 0 nothing, 1 a table, 2 a section */
#define L1_USER     (1u << 5 | 1)       /* a table in domain 1 */
#define L1_SECTION  0x41Eu              /* RAM: write-back, the kernel's, not run */
#define E_PAGE      2u
#define E_XN        1u
#define E_B         (1u << 2)
#define E_C         (1u << 3)
#define E_AP(n)     ((uint32_t)(n) << 4)        /* 1 the kernel's, 2 and it read by programs, 3 written too */
#define E_TEX(n)    ((uint32_t)(n) << 6)
#define E_APX       (1u << 9)           /* nobody writes */
#define E_NG        (1u << 11)          /* the ASID's own */
#define E_WC        E_TEX(1)            /* normal, not cached; a device's: B alone */

static uint32_t leaf(uint64_t pa, uint64_t f, int user)
{
    uint32_t e = (uint32_t)pa | E_PAGE | (f & PTE_PCD ? E_B : f & PTE_PWT ? E_WC : E_B | E_C);
    if (f & PTE_U)
        e |= f & PTE_W ? E_AP(3) : E_APX | E_AP(2);
    else
        e |= f & PTE_W ? E_AP(1) : E_APX | E_AP(1);
    return e | (f & PTE_NX ? E_XN : 0) | (user ? E_NG : 0);
}

/* swap (mm/swap.c, ticket 0216). An entry whose low two bits are 0 is no
   page to the CPU, and the rest of it ours:
   - a swap entry's number, in 28 bits (8 areas of 2^25 pages), with B but not C;
   - a page asked about (vm_young): a program's in RAM, which always has B
     and C and no TEX: as it was, but for XN kept in one of TEX's bits. It
     faults, and vm_used makes it whole. */
#define E_SOFT      E_B
#define E_OLD       (E_TEX(2) | E_B | E_C)
#define E_OLD_XN    E_TEX(1)

static int is_soft(uint32_t e) { return (e & (3 | E_B | E_C)) == E_SOFT; }
static int there(uint32_t e) { return e && !is_soft(e); }

static uint32_t whole(uint32_t e)       /* as it was before it was asked about */
{
    if ((e & 3) || !there(e))
        return e;
    return (e & ~E_TEX(7)) | E_PAGE | (e & E_OLD_XN ? E_XN : 0);
}

static uint64_t flags_of(uint32_t e)
{
    e = whole(e);
    if (!(e & E_PAGE))
        return 0;
    uint32_t how = e & (E_B | E_C | E_TEX(7));
    return (e & 0xFFFFF000u) | PTE_P | (e & E_APX ? 0 : PTE_W) | (e & E_AP(2) ? PTE_U : 0) | (e & E_XN ? PTE_NX : 0) |
           (how == E_B ? PTE_PCD | PTE_PWT : how == E_WC ? PTE_PWT : 0);
}

static void put(uint32_t *at, uint32_t e)
{
    *(volatile uint32_t *)at = e;
    write_cp((uint32_t)(unsigned long)at, 0, c7, c10, 1);       /* its line to memory */
    dsb_sy();
}

uint64_t vm_kernel_pml4(void)
{
    return image_phys(boot_l1);
}

/* ---- ASIDs, as arm's (arch/arm/vm.c): 1..255, 0 the empty table's ---- */

#define NASID 256
static uint64_t asid_owner[NASID];      /* its tables; 0: free, and nothing of it in the TLB */

static int asid_find(uint64_t pml4)     /* 0: it has none, so the TLB has nothing of it */
{
    for (int k = 0, a = 1 + (int)((pml4 >> 13) % (NASID - 1)); k < NASID - 1; k++, a = a % (NASID - 1) + 1)
        if (asid_owner[a] == pml4)
            return a;
    return 0;
}

static void asid_flush(int a)
{
    write_cp((uint32_t)a, 0, c8, c7, 2);
    dsb_sy();
    isb();
}

static int asid_get(uint64_t pml4)
{
    static unsigned turn;
    int first = 1 + (int)((pml4 >> 13) % (NASID - 1)), a = asid_find(pml4);
    if (a)
        return a;
    for (int k = 0; k < NASID - 1 && !a; k++)
        if (!asid_owner[(first + k - 1) % (NASID - 1) + 1])
            a = (first + k - 1) % (NASID - 1) + 1;
    if (!a) {
        do                              /* (another's, that does not run) */
            a = (int)(turn++ % (NASID - 1)) + 1;
        while (asid_owner[a] == this_cpu->cr3);
        asid_flush(a);
    }
    asid_owner[a] = pml4;
    return a;
}

void vm_switch(uint64_t pml4)
{
    int none = pml4 == vm_kernel_pml4();
    int asid = none ? 0 : asid_get(pml4);
    write_cp(0, 0, c13, c0, 1);         /* (nothing walked meanwhile gets either one's number) */
    isb();
    write_cp((uint32_t)(none ? image_phys(empty_l1) : pml4), 0, c2, c0, 0);
    isb();
    write_cp((uint32_t)asid, 0, c13, c0, 1);
    write_cp(0, 0, c7, c5, 6);          /* (branches are predicted by address alone) */
    dsb_sy();
    isb();
    this_cpu->cr3 = pml4;
}

/* ---- the TLB, the instruction cache ---- */

static void tlb_va(uint64_t pml4, uint64_t va)
{
    int asid = pml4 == vm_kernel_pml4() ? 0 : asid_find(pml4);
    if (pml4 != vm_kernel_pml4() && !asid)
        return;
    write_cp(((uint32_t)va & ~0xFFFu) | (uint32_t)asid, 0, c8, c7, 1);
    dsb_sy();
    isb();
}

static void tlb_everything(void)
{
    write_cp(0, 0, c8, c7, 0);
    dsb_sy();
    isb();
}

void tlb_poll(void) { }
void bkl_taken(void) { }

/* (cleaned to memory; the whole instruction cache, four times: an ARM1176
   may miss a line with one, its erratum 411920) */
void sync_code(uint64_t pa, uint64_t n)
{
    uint32_t a = (uint32_t)(unsigned long)P2V(pa) & ~31u, end = (uint32_t)(unsigned long)P2V(pa + n);
    for (; a < end; a += 32)
        write_cp(a, 0, c7, c10, 1);
    dsb_sy();
    for (int i = 0; i < 4; i++)
        write_cp(0, 0, c7, c5, 0);
    __asm__ volatile (".rept 11\n\tnop\n\t.endr");
    write_cp(0, 0, c7, c5, 6);
    dsb_sy();
    isb();
}

void vm_code_written(uint64_t pa, uint64_t n)
{
    sync_code(pa, n);
}

/* ---- the kernel's own maps ---- */

#define EARLY_TABLES 8
static uint8_t early_tables[EARLY_TABLES][PAGE_SIZE] __attribute__((aligned(4096)));
static int early_used;

static uint64_t table_alloc(void)       /* zeroed (in memory too); before the allocator runs, from the image */
{
    uint64_t t = vm_up ? frame_alloc() : early_used < EARLY_TABLES ? image_phys(early_tables[early_used++]) : 0;
    if (!t)
        return 0;
    page_tables += vm_up != 0;
    for (uint32_t i = 0; i < 4096; i += 32)
        write_cp((uint32_t)(unsigned long)P2V(t) + i, 0, c7, c10, 1);
    dsb_sy();
    return t;
}

/* RAM into the direct map by the MiB (a partly covered one too: the ends of
   RAM); what is out of its reach is no RAM to anyone after this */
void vm_map_ram(void)
{
    const uint64_t MB = 1ULL << 20, top = RAM_BASE + DIRECT_MAP_SIZE;
    uint64_t lost = 0;
    int k = 0;
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len, was = hi - lo;
        if (lo < RAM_BASE)
            lo = RAM_BASE;
        if (hi > top)
            hi = top;
        lost += lo < hi ? was - (hi - lo) : was;
        if (lo >= hi)
            continue;
        boot.mmap[k].addr = lo;
        boot.mmap[k].len = hi - lo;
        boot.mmap[k++].type = boot.mmap[i].type;
        for (uint64_t a = lo & ~(MB - 1); a < hi; a += MB)
            put(&boot_l1[(uint32_t)(a + DIRECT_MAP) >> 20], (uint32_t)a | L1_SECTION);
    }
    boot.nmmap = k;
    tlb_everything();
    if (lost)
        kprintf("rainyday: %llu MiB of RAM out of a 32-bit kernel's reach, not used\n", (unsigned long long)lost >> 20);
}

uint64_t arch_direct_map(uint64_t top) { return top; }

static uint64_t iomap_next = IOMAP_BASE;

static void *io_map(uint64_t pa, uint64_t size, uint64_t how)
{
    uint64_t first = PAGE_ROUND_DOWN(pa), end = PAGE_ROUND_UP(pa + size), va = iomap_next;
    if (va + (end - first) > IOMAP_BASE + IOMAP_SIZE || end > 1ULL << 32)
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

/* off boot.S's identity map: TTBR0 the lower half's alone from here on */
void vm_init(void)
{
    vm_up = 1;
    write_cp(1, 0, c2, c0, 2);          /* TTBCR.N = 1: 2 GiB each; before TTBR0 changes, which had them all */
    isb();
    vm_switch(vm_kernel_pml4());
    tlb_everything();
}

/* ---- address spaces ---- */

/* Top tables, 8 KiB each, aligned: taken 8 at a time (a search through all
   of RAM) and kept from then on, empty ones in a list by their first word
   but one. (That word is a program's second MiB: cleared again.) */
#define ROOT_SIZE 8192u
static uint32_t roots_free;             /* physical; 0: none */

static void root_give(uint32_t pa)      /* (all zeros, in memory too) */
{
    ((uint32_t *)P2V(pa))[1] = roots_free;
    roots_free = pa;
}

uint64_t vm_create(void)
{
    if (!roots_free) {
        uint64_t pa = frames_alloc_contig(8 * ROOT_SIZE / PAGE_SIZE, ROOT_SIZE);
        if (!pa)
            return 0;
        page_tables += 8 * ROOT_SIZE / PAGE_SIZE;
        for (uint32_t i = 0; i < 8 * ROOT_SIZE; i += 32)
            write_cp((uint32_t)(unsigned long)P2V(pa) + i, 0, c7, c10, 1);
        for (uint32_t i = 0; i < 8; i++)
            root_give((uint32_t)pa + i * ROOT_SIZE);
    }
    uint32_t pa = roots_free, *top = P2V(pa);
    roots_free = top[1];
    put(&top[1], 0);
    return pa;
}

static int is_user(uint64_t pml4, uint64_t va)
{
    return va < USER_TOP && pml4 != vm_kernel_pml4();
}

/* the entry for va (its table made if create); 0: none */
static uint32_t *walk(uint64_t pml4, uint64_t va, int create)
{
    int kernel = pml4 == vm_kernel_pml4();
    if (kernel ? va < KERNEL_LOW || va >> 32 : va >= USER_TOP)
        return 0;
    uint32_t *top = kernel ? boot_l1 : P2V(pml4), i = (uint32_t)va >> 20;
    if ((top[i] & L1_KIND) == 2)
        return 0;                       /* (the direct map) */
    if (!top[i]) {
        uint64_t t = create ? table_alloc() : 0;
        if (!t)
            return 0;
        for (uint32_t k = 0; k < 4; k++)
            put(&top[(i & ~3u) + k], ((uint32_t)t + k * 1024) | (kernel ? 1 : L1_USER));
    }
    return (uint32_t *)P2V(top[i] & ~0x3FFu) + ((uint32_t)va >> 12 & 255);
}

int vm_map_huge(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags) { (void)pml4; (void)va; (void)pa; (void)flags; return -1; }
int vm_is_huge(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; return 0; }
uint64_t vm_unmap_huge(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; return 0; }

/* the zero page is never writable through a user's map (ticket 0109) */
static uint64_t kept_ro(uint64_t pa, uint64_t flags)
{
    return pa == frame_kept && pa && (flags & PTE_U) ? flags & ~PTE_W : flags;
}

static int runs(uint64_t flags)         /* a program may run it: its caches first */
{
    return (flags & PTE_U) && !(flags & (PTE_NX | PTE_PCD));
}

int vm_map(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    uint32_t *e = pa >> 32 ? 0 : walk(pml4, va, 1);
    if (!e)
        return -1;
    int user = is_user(pml4, va);
    if (*e) {
        put(e, 0);
        tlb_va(pml4, va);
    }
    if (user && runs(flags))
        sync_code(pa, PAGE_SIZE);
    put(e, leaf(pa, kept_ro(pa, flags), user));
    isb();
    return 0;
}

uint64_t vm_unmap(uint64_t pml4, uint64_t va)
{
    uint32_t *e = walk(pml4, va, 0);
    if (!e || !there(*e))
        return 0;
    uint64_t pa = *e & 0xFFFFF000u;
    put(e, 0);
    tlb_va(pml4, va);
    return pa;
}

int vm_protect(uint64_t pml4, uint64_t va, uint64_t flags)
{
    uint32_t *e = walk(pml4, va, 0);
    if (!e || !there(*e))
        return 0;
    int user = is_user(pml4, va);
    uint64_t pa = *e & 0xFFFFF000u, was = flags_of(*e);
    if (user && runs(flags))
        sync_code(pa, PAGE_SIZE);
    if ((was ^ flags) & (PTE_PCD | PTE_PWT)) {  /* (another memory type: not in place) */
        put(e, 0);
        tlb_va(pml4, va);
    }
    put(e, leaf(pa, kept_ro(pa, flags), user));
    tlb_va(pml4, va);
    return 1;
}

uint64_t vm_entry(uint64_t pml4, uint64_t va)
{
    uint32_t *e = walk(pml4, va, 0);
    return e ? flags_of(*e) : 0;
}

uint64_t vm_lookup(uint64_t pml4, uint64_t va)
{
    uint64_t e = vm_entry(pml4, va);
    return e & PTE_P ? PTE_ADDR(e) : 0;
}

static uint64_t next(uint64_t pml4, uint64_t va, uint64_t end, int soft)
{
    uint64_t stop = end < USER_TOP ? end : USER_TOP;
    va &= ~0xFFFULL;
    while (va < stop) {
        uint32_t *e = walk(pml4, va, 0);
        if (e && (soft ? is_soft(*e) : there(*e)))
            return va;
        va = e ? va + 4096 : (va & ~0x3FFFFFULL) + 0x400000;    /* (no table: none for its 4 MiB) */
    }
    return end;
}

uint64_t vm_next(uint64_t pml4, uint64_t va, uint64_t end) { return next(pml4, va, end, 0); }
uint64_t vm_next_soft(uint64_t pml4, uint64_t va, uint64_t end) { return next(pml4, va, end, 1); }

int vm_set_soft(uint64_t pml4, uint64_t va, uint64_t val)
{
    uint64_t v = val - 1;
    if (val && (v >> 35 || (uint32_t)v >> 25))
        return -1;                      /* (no room for so large a number) */
    uint32_t *e = walk(pml4, va, val != 0);
    if (!e)
        return val ? -1 : 0;
    if (there(*e))
        return -1;
    put(e, val ? (uint32_t)(v >> 32) << 29 | (uint32_t)v << 4 | E_SOFT : 0);
    return 0;
}

uint64_t vm_get_soft(uint64_t pml4, uint64_t va)
{
    uint32_t *e = walk(pml4, va, 0);
    return e && is_soft(*e) ? ((uint64_t)(*e >> 29) << 32 | (*e >> 4 & 0x1FFFFFF)) + 1 : 0;
}

/* (what the TLB still has goes on working: the page then only looks unused for longer) */
int vm_young(uint64_t pml4, uint64_t va)
{
    uint32_t *e = walk(pml4, va, 0);
    if (!e || !(*e & E_PAGE) || (*e & (E_B | E_C | E_TEX(7))) != (E_B | E_C))
        return 0;
    put(e, (*e & ~3u) | E_OLD | (*e & E_XN ? E_OLD_XN : 0));
    return 1;
}

void vm_used(uint64_t pml4, uint64_t va)
{
    uint32_t *e = walk(pml4, va, 0);
    if (!e || whole(*e) == *e)
        return;
    put(e, whole(*e));
    isb();
}

void vm_destroy(uint64_t pml4)
{
    if (this_cpu->cr3 == pml4)
        vm_switch(vm_kernel_pml4());
    int asid = asid_find(pml4);
    if (asid) {
        asid_flush(asid);
        asid_owner[asid] = 0;
    }
    uint32_t *top = P2V(pml4);
    for (int i = 0; i < 2048; i += 4) {
        if (!top[i])
            continue;
        uint32_t t = top[i] & ~0x3FFu, *e = P2V(t);
        for (int k = 0; k < 1024; k++)
            if (there(e[k]))
                frame_free(e[k] & 0xFFFFF000u);
        for (int k = 0; k < 4; k++)
            put(&top[i + k], 0);
        frame_free(t);
        page_tables--;
    }
    root_give((uint32_t)pml4);
}

/* ---- changes in batches: one CPU, nothing to put off ---- */

void tlb_defer_begin(void) { }
void tlb_defer_end(void) { }
void tlb_defer_now(void) { }
void frame_free_flushed(uint64_t pa) { if (pa) frame_free(pa); }
void frames_free_huge_flushed(uint64_t pa) { frames_free_huge(pa); }

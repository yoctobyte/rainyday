/* Rainyday aarch64: 4-level page tables, 4 KiB pages. A process's are its
   own (TTBR0); the kernel's (TTBR1, boot_pgd) are one set for all.

   mm/vm.h's PTE_ flags are the interface, as on x86-64: they are made into
   descriptors here (hw) and back (sw), and nothing outside sees one.

   The TLB: an entry made where there was none needs only the store seen by
   the walkers (DSB, ISB); a change is a TLBI by address, for every address
   space and every CPU at once ("is"), so
   there is nothing to ask of the other CPUs. A valid entry is never
   replaced by another translation but through an invalid one
   (break-before-make). */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../lib/string.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "asm/smp.h"
#include "arm64.h"

extern uint64_t boot_pgd[512], direct_pud[512], empty_pgd[512];        /* boot.S */

/* descriptors */
#define D_VALID (1UL << 0)
#define D_TABLE (1UL << 1)              /* a table; at the last level a page (without it a block) */
#define D_ATTR(n) ((uint64_t)(n) << 2)  /* MAIR's: 0 write-back, 1 device, 2 non-cacheable */
#define D_USER  (1UL << 6)              /* AP[1]: EL0 may */
#define D_RO    (1UL << 7)              /* AP[2] */
#define D_ISH   (3UL << 8)
#define D_AF    (1UL << 10)
#define D_NG    (1UL << 11)             /* not global: gone when TTBR0 changes hands */
#define D_PXN   (1UL << 53)
#define D_UXN   (1UL << 54)
#define D_ADDR(e) ((e) & 0x0000FFFFFFFFF000UL)

int nx_supported = 1;
int pat_wc = 1;                         /* (write-combining: normal non-cacheable) */

/* mm/vm.h's flags as a descriptor's bits. A program's page is never the
   kernel's to run (PXN), the kernel's never a program's (UXN). PTE_NX
   without PTE_U, as with: what a program may not reach it may not run */
static uint64_t hw(uint64_t f, int user)
{
    uint64_t d = D_VALID | D_AF | D_ISH;
    if (!(f & PTE_PS))
        d |= D_TABLE;
    if (f & PTE_PCD)
        d |= D_ATTR(1);
    else if (f & PTE_PWT)
        d |= D_ATTR(2);
    if (!(f & PTE_W))
        d |= D_RO;
    if (user)
        d |= D_NG | D_PXN | (f & PTE_U ? D_USER : 0) | (f & PTE_NX ? D_UXN : 0);
    else
        d |= D_UXN | (f & PTE_NX ? D_PXN : 0);
    return d;
}

static uint64_t sw(uint64_t d, int user)
{
    if (!(d & D_VALID))
        return 0;
    uint64_t f = D_ADDR(d) | PTE_P;
    if (!(d & D_TABLE))
        f |= PTE_PS;
    if ((d & D_ATTR(7)) == D_ATTR(1))
        f |= PTE_PCD | PTE_PWT;
    else if ((d & D_ATTR(7)) == D_ATTR(2))
        f |= PTE_PWT;
    if (!(d & D_RO))
        f |= PTE_W;
    if (d & D_USER)
        f |= PTE_U;
    if (d & (user ? D_UXN : D_PXN))
        f |= PTE_NX;
    return f;
}

uint64_t vm_kernel_pml4(void)
{
    return image_phys(boot_pgd);
}

/* ---- the TLB ---- */

static int defer_depth, tlb_owed;       /* (below) */

/* va's old translations, and the walks to it, out of every CPU's TLB; the
   wait for that is put off inside a batch */
static void tlb_va(uint64_t va)
{
    dsb_ishst();
    __asm__ volatile ("tlbi vaae1is, %0" : : "r"((va >> 12) & 0xFFFFFFFFFFFUL) : "memory");
    if (defer_depth) {
        tlb_owed = 1;
        return;
    }
    dsb_ish();
    isb();
}

static void tlb_va_now(uint64_t va)
{
    tlb_va(va);
    dsb_ish();
    isb();
}

/* an entry stored where none was: the walkers see it from here */
static void made(void)
{
    dsb_ishst();
    isb();
}

/* ---- instructions ---- */

/* bytes at pa about to be run as code: out of the data cache to where
   instruction fetches look, and the instruction caches told, unless the
   CPU says it needs neither (CTR_EL0's IDC, DIC) */
static void sync_code(uint64_t pa, uint64_t n)
{
    uint64_t ctr = read_sysreg(ctr_el0);
    uint64_t line = 4UL << ((ctr >> 16) & 0xF);
    if (!(ctr >> 28 & 1))
        for (uint64_t a = (uint64_t)P2V(pa), end = a + n; a < end; a += line)
            __asm__ volatile ("dc cvau, %0" : : "r"(a) : "memory");
    dsb_ish();
    if (!(ctr >> 29 & 1))
        __asm__ volatile ("ic ialluis" : : : "memory");
    dsb_ish();
    isb();
}

void vm_code_written(uint64_t pa, uint64_t n)
{
    sync_code(pa & ~63UL, n + (pa & 63));
}

/* ---- the kernel's own maps ---- */

static int vm_up;                       /* the frame allocator runs */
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

/* RAM [lo, hi) into the direct map: whole GiBs as one block, the rest of a
   GiB in 2 MiB ones (a partly covered 2 MiB too: the ends of RAM), so
   that no device register beside RAM gets a cacheable alias. boot.S has
   the GiBs of the image and the tree there already, whole: made finer
   here when they are not all RAM (nothing uses the direct map meanwhile:
   the image runs in its own map, the stack too) */
static uint64_t ram_bits(uint64_t pa)
{
    return pa | hw(PTE_W | PTE_NX | PTE_PS, 0);
}

static void map_ram(uint64_t *pud, uint64_t lo, uint64_t hi)
{
    const uint64_t GB = 1UL << 30, MB2 = 2UL << 20;
    lo &= ~(MB2 - 1);
    hi = (hi + MB2 - 1) & ~(MB2 - 1);
    while (lo < hi) {
        uint64_t gb = lo & ~(GB - 1), end = gb + GB < hi ? gb + GB : hi;
        uint64_t *e = &pud[(gb >> 30) & 511];
        if (lo == gb && end == gb + GB) {
            *e = ram_bits(gb);
        } else {
            uint64_t t;
            if ((*e & (D_VALID | D_TABLE)) == (D_VALID | D_TABLE)) {
                t = D_ADDR(*e);
            } else {
                t = table_alloc();
                if (!t)
                    panic("vm: too many pieces of RAM");
                *e = 0;
                tlb_va_now(DIRECT_MAP + gb);
                __asm__ volatile ("tlbi vmalle1is" : : : "memory");
                dsb_ish();
                *e = t | D_VALID | D_TABLE;
            }
            made();
            uint64_t *pmd = (uint64_t *)(KERNEL_VMA + (t - kernel_delta));  /* (an early table: in the image) */
            if (vm_up || t < kernel_delta || t >= kernel_delta + (64UL << 20))
                pmd = P2V(t);
            for (uint64_t a = lo; a < end; a += MB2)
                pmd[(a >> 21) & 511] = ram_bits(a);
        }
        lo = end;
    }
    made();
}

void vm_map_ram(void)
{
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len;
        if (hi > DIRECT_MAP_SIZE)
            hi = DIRECT_MAP_SIZE;
        if (lo < hi)
            map_ram(direct_pud, lo, hi);
    }
}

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
            uint64_t *slot = &boot_pgd[((DIRECT_MAP + lo) >> 39) & 511];
            if (!(*slot & D_VALID)) {
                *slot = V2P(pmm_early_alloc(PAGE_SIZE)) | D_VALID | D_TABLE;
                made();
            }
            map_ram(P2V(D_ADDR(*slot)), lo, end < hi ? end : hi);
            lo = end;
        }
    }
    return top > DIRECT_MAP_SIZE ? top : DIRECT_MAP_SIZE;
}

void vm_init(void)
{
    vm_up = 1;
    vm_leave_idmap();
}

static uint64_t iomap_next = IOMAP_BASE;      /* (under the big kernel lock, like the rest) */

/* never in the direct map: that is write-back memory, RAM only */
void *ioremap(uint64_t pa, uint64_t size)
{
    uint64_t first = PAGE_ROUND_DOWN(pa), end = PAGE_ROUND_UP(pa + size);
    uint64_t va = iomap_next;
    if (va + (end - first) > IOMAP_BASE + IOMAP_SIZE)
        return 0;
    for (uint64_t a = first; a < end; a += PAGE_SIZE, va += PAGE_SIZE)
        if (vm_map(vm_kernel_pml4(), va, a, PTE_W | PTE_PWT | PTE_PCD | PTE_NX) < 0)
            return 0;
    void *r = (void *)(iomap_next + (pa - first));
    iomap_next = va;
    return r;
}

/* ---- address spaces ---- */

/* ASIDs: a TLB entry of a program's carries its space's number, so a switch
   drops nothing. 1..255 (every CPU has 8 bits), each given to a space when
   it first runs and kept until the space goes or another needs the number;
   0 is the empty table's. A space has the same number on every CPU. */
#define NASID 256
static uint64_t asid_owner[NASID];      /* its tables; 0: free, and nothing of it in any TLB */

static void asid_flush(int a)
{
    dsb_ishst();
    __asm__ volatile ("tlbi aside1is, %0" : : "r"((uint64_t)a << 48) : "memory");
    dsb_ish();
    isb();
}

static int loaded(uint64_t pml4)        /* on some CPU (a program may be running on it) */
{
    for (int i = 0; i < MAXCPU; i++)
        if (cpus[i].cr3 == pml4)
            return 1;
    return 0;
}

static int asid_first(uint64_t pml4)    /* where the search for its number starts */
{
    return (int)((pml4 >> 12) % (NASID - 1));
}

static int asid_get(uint64_t pml4)
{
    static unsigned turn;
    int first = asid_first(pml4), take = 0;
    for (int k = 0; k < NASID - 1; k++) {
        int a = 1 + (first + k) % (NASID - 1);
        if (asid_owner[a] == pml4)
            return a;
        if (!take && !asid_owner[a])
            take = a;
    }
    if (!take) {                        /* none free: another's, that runs nowhere (MAXCPU < NASID) */
        for (int k = (int)(turn++ % 8); !take; k++) {
            int a = 1 + (first + k) % (NASID - 1);
            if (!loaded(asid_owner[a]))
                take = a;
        }
        asid_flush(take);
    }
    asid_owner[take] = pml4;
    return take;
}

/* under the big lock, but for the empty table's */
void vm_switch(uint64_t pml4)
{
    int none = pml4 == vm_kernel_pml4();
    write_sysreg(none ? image_phys(empty_pgd) : pml4 | (uint64_t)asid_get(pml4) << 48, ttbr0_el1);
    isb();
    this_cpu->cr3 = pml4;
}

/* this CPU off boot.S's identity map, whose entries belong to no ASID */
void vm_leave_idmap(void)
{
    vm_switch(vm_kernel_pml4());
    __asm__ volatile ("dsb nshst\n\ttlbi vmalle1\n\tdsb nsh\n\tisb" : : : "memory");
}

uint64_t vm_create(void)
{
    return table_alloc();
}

/* ---- transparent huge pages, as on x86-64 (arch/x86_64/vm.c, ticket 0107):
   a block over 512 frames in a row, each with the reference a page entry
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

static int is_table(uint64_t e) { return (e & (D_VALID | D_TABLE)) == (D_VALID | D_TABLE); }
static int is_block(uint64_t e) { return (e & (D_VALID | D_TABLE)) == D_VALID; }

/* a block made a table of 512 pages (the same frames and rights); -1: no
   frame for it. A program on another CPU that touches it in the moment it
   is out faults, waits for the lock and finds it back */
static int split(uint64_t *pde, uint64_t va)
{
    uint64_t t = nreserve ? split_reserve[--nreserve] : frame_alloc();
    if (!t)
        return -1;
    page_tables++;
    uint64_t e = *pde, *pt = P2V(t);
    for (int i = 0; i < 512; i++)
        pt[i] = (e + (uint64_t)i * PAGE_SIZE) | D_TABLE;
    *pde = 0;
    tlb_va_now(va & ~(HUGE - 1));
    *pde = t | D_VALID | D_TABLE;
    made();
    huge_pages--;
    return 0;
}

static int is_user(uint64_t pml4, uint64_t va)
{
    return va < USER_TOP && pml4 != vm_kernel_pml4();
}

/* the level-2 entry for va (tables above made if create); 0: none */
static uint64_t *walk_pd(uint64_t pml4, uint64_t va, int create)
{
    if (pml4 == vm_kernel_pml4() ? va < DIRECT_MAP : va >= USER_TOP)
        return 0;                       /* (a program's space: only its half) */
    uint64_t *table = pml4 == vm_kernel_pml4() ? boot_pgd : P2V(pml4);
    for (int shift = 39; shift > 21; shift -= 9) {
        uint64_t *e = &table[(va >> shift) & 511];
        if (is_block(*e))
            return 0;
        if (!(*e & D_VALID)) {
            if (!create)
                return 0;
            uint64_t t = table_alloc();
            if (!t)
                return 0;
            dsb_ishst();                /* (its zeros before it) */
            *e = t | D_VALID | D_TABLE;
        }
        table = P2V(D_ADDR(*e));
    }
    return &table[(va >> 21) & 511];
}

int vm_map_huge(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    if (((va | pa) & (HUGE - 1)) || !is_user(pml4, va))
        return -1;
    if (reserve_fill() < SPLIT_RESERVE / 2)
        return -1;
    uint64_t *pde = walk_pd(pml4, va, 1);
    if (!pde || is_block(*pde))
        return -1;
    if (*pde & D_VALID) {
        uint64_t t = D_ADDR(*pde), *pt = P2V(t);        /* a table left empty (after munmap): freed */
        for (int i = 0; i < 512; i++)
            if (pt[i])
                return -1;
        *pde = 0;
        tlb_va_now(va);
        frame_free(t);
        page_tables--;
    }
    if (!(flags & PTE_NX))
        sync_code(pa, HUGE);
    *pde = pa | hw(flags | PTE_PS, 1);
    made();
    huge_pages++;
    return 0;
}

int vm_is_huge(uint64_t pml4, uint64_t va)
{
    uint64_t *pde = is_user(pml4, va) ? walk_pd(pml4, va, 0) : 0;
    return pde && is_block(*pde);
}

uint64_t vm_unmap_huge(uint64_t pml4, uint64_t va)
{
    if ((va & (HUGE - 1)) || !vm_is_huge(pml4, va))
        return 0;
    uint64_t *pde = walk_pd(pml4, va, 0);
    uint64_t base = D_ADDR(*pde);
    *pde = 0;
    huge_pages--;
    tlb_va(va);
    return base;
}

/* The entry for va at the last level, creating tables on the way if asked.
   A program's huge page is split when splitting (a change to one of its
   pages), else it has no entry (vm_entry reads it itself). */
static uint64_t *walk(uint64_t pml4, uint64_t va, int create, int splitting)
{
    uint64_t *pde = walk_pd(pml4, va, create);
    if (!pde)
        return 0;
    if (is_block(*pde)) {
        if (!splitting || !is_user(pml4, va))
            return 0;
        if (split(pde, va) < 0) {
            static int said;
            if (!said++)
                kprintf("vm: no memory to split a huge page (%#lx)\n", (unsigned long)va);
            return 0;
        }
    }
    if (!(*pde & D_VALID)) {
        if (!create)
            return 0;
        uint64_t t = table_alloc();
        if (!t)
            return 0;
        dsb_ishst();
        *pde = t | D_VALID | D_TABLE;
    }
    return (uint64_t *)P2V(D_ADDR(*pde)) + ((va >> 12) & 511);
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
    uint64_t *e = walk(pml4, va, 1, 1);
    if (!e)
        return -1;
    if (*e & D_VALID) {
        *e = 0;
        tlb_va_now(va);
    }
    if (user && (flags & PTE_U) && !(flags & (PTE_NX | PTE_PCD)))
        sync_code(pa, PAGE_SIZE);
    *e = pa | hw(flags & ~PTE_PS, user);
    made();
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
        dsb_ish();
        isb();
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
    uint64_t *e = walk(pml4, va, 0, 1);
    if (!e || !(*e & D_VALID))
        return 0;
    uint64_t pa = D_ADDR(*e);
    *e = 0;
    tlb_va(va);
    return pa;
}

/* The first page in [va, end) that is mapped, or end. Tables that are not
   there are stepped over whole, so a sparse range costs little. */
uint64_t vm_next(uint64_t pml4, uint64_t va, uint64_t end)
{
    va = va & ~0xFFFUL;
    uint64_t stop = end < USER_TOP ? end : USER_TOP;
    while (va < stop) {
        uint64_t *table = P2V(pml4);
        int shift = 39;
        for (; shift > 12; shift -= 9) {
            uint64_t e = table[(va >> shift) & 511];
            if (is_block(e))
                return va;              /* (a huge page: each of its pages is mapped) */
            if (!is_table(e))
                break;
            table = P2V(D_ADDR(e));
        }
        if (shift == 12 && (table[(va >> 12) & 511] & D_VALID))
            return va;
        uint64_t step = 1UL << shift;
        uint64_t next = (va & ~(step - 1)) + step;
        if (next <= va)
            break;
        va = next;
    }
    return end;
}

/* The page table entry for va, in mm/vm.h's flags (0: none); a page of a
   huge one as its own entry would be */
uint64_t vm_entry(uint64_t pml4, uint64_t va)
{
    if (vm_is_huge(pml4, va)) {
        uint64_t d = *walk_pd(pml4, va, 0);
        return (sw(d, 1) & ~PTE_PS) + (va & (HUGE - 1) & ~0xFFFUL);
    }
    uint64_t *e = walk(pml4, va, 0, 0);
    return e ? sw(*e, is_user(pml4, va)) : 0;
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
    uint64_t *e = walk(pml4, va, 0, 1);
    if (!e && vm_is_huge(pml4, va)) {
        /* no memory to split it: the whole 2 MiB made no more than both
           allow; a fault after gives the rest back, page by page */
        uint64_t *pde = walk_pd(pml4, va, 0);
        uint64_t f = sw(*pde, 1), keep = f & flags & (PTE_W | PTE_U);
        *pde = PTE_ADDR(f) | hw((f & ~(PTE_W | PTE_U) & ~PTE_ADDR(~0UL)) | keep | (flags & PTE_NX) | PTE_PS, 1);
        tlb_va(va);
        return 1;
    }
    if (!e || !(*e & D_VALID))
        return 0;
    uint64_t pa = D_ADDR(*e), was = sw(*e, user);
    flags = kept_ro(pa, flags, "vm_protect", __builtin_return_address(0)) & ~PTE_PS;
    if (user && (flags & PTE_U) && !(flags & (PTE_NX | PTE_PCD)))
        sync_code(pa, PAGE_SIZE);
    if ((was ^ flags) & (PTE_PCD | PTE_PWT)) {  /* (another memory type: not in place) */
        *e = 0;
        tlb_va_now(va);
    }
    *e = pa | hw(flags, user);
    tlb_va(va);
    return 1;
}

/* Free every page and table of a program's space. */
static void free_table(uint64_t table, int level)
{
    uint64_t *t = P2V(table);
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & D_VALID))
            continue;
        if (level == 1)
            frame_free(D_ADDR(t[i]));
        else if (is_block(t[i])) {      /* a huge page: its 512 frames' references */
            frames_free_huge(D_ADDR(t[i]));
            huge_pages--;
        } else
            free_table(D_ADDR(t[i]), level - 1);
    }
    frame_free(table);
    page_tables--;
}

void vm_destroy(uint64_t pml4)
{
    if (this_cpu->cr3 == pml4)
        vm_switch(vm_kernel_pml4());
    tlb_release(pml4);
    for (int a = 1; a < NASID; a++)
        if (asid_owner[a] == pml4) {
            asid_flush(a);
            asid_owner[a] = 0;
        }
    free_table(pml4, 4);
}

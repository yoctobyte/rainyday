/* Rainyday s390x: page tables. Its levels are not alike (a program's: 2048
   entries of 2 GiB, 2048 of 1 MiB, 256 pages), so arch/common/vm.c does not
   serve. Here a frame holds the page tables of two MiB in a row, given to
   their two segment entries at once: so a page table is of 512 pages, as
   elsewhere, and a huge page (2 MiB) is two large segments.

   mm/vm.h's PTE_ flags are the interface, as everywhere.

   A valid entry is changed by the instructions made for it alone: IPTE and
   IDTE mark it invalid and take it out of every CPU's TLB, and are done when
   they are; then the new one is stored. So nothing is put off, and
   no CPU is sent a message. An entry that was not valid is in no TLB. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../lib/string.h"
#include "../../kprintf.h"
#include "../../panic.h"
#include "../../errno.h"
#include "../../proc.h"
#include "asm/smp.h"
#include "s390.h"

int nx_supported = 1;
int pat_wc = 1;
int vm_up;
uint64_t page_tables, huge_pages;       /* frames holding page tables; blocks in programs' */

/* what the CPU does not look at in a page's or a large segment's entry */
#define S_THERE 1UL                     /* a page (maybe not valid: PROT_NONE) */
#define S_USER  2UL                     /* PTE_U: valid */
#define S_PCD   4UL                     /* (a page's only: what memory it is makes no difference here) */
#define S_PWT   8UL
#define PG_SOFT (PG_INVALID | S_PCD)    /* and no S_THERE: a swap entry's number (mm/swap.c, ticket 0216) */

static uint64_t leaf(uint64_t pa, uint64_t f, int user, uint64_t invalid)
{
    uint64_t e = pa | S_THERE;
    if (!(f & PTE_W))
        e |= PG_PROTECT;
    if ((f & PTE_NX) && nx_supported)
        e |= PG_NOEXEC;
    if (f & PTE_U)
        e |= S_USER;
    else if (user)
        e |= invalid;
    if (invalid == PG_INVALID)
        e |= (f & PTE_PCD ? S_PCD : 0) | (f & PTE_PWT ? S_PWT : 0);
    return e;
}

static uint64_t page_flags(uint64_t e)
{
    if (!(e & S_THERE))
        return 0;
    return (e & ~0xFFFUL) | PTE_P | (e & PG_PROTECT ? 0 : PTE_W) | (e & S_USER ? PTE_U : 0) |
           (e & PG_NOEXEC ? PTE_NX : 0) | (e & S_PCD ? PTE_PCD : 0) | (e & S_PWT ? PTE_PWT : 0);
}

static inline int is_table(uint64_t e) { return !(e & (TBL_INVALID | TBL_LARGE)); }
static inline int is_block(uint64_t e) { return (e & (TBL_LARGE | S_THERE)) == (TBL_LARGE | S_THERE); }

uint64_t vm_kernel_pml4(void)
{
    return image_phys(kernel_r2);
}

/* ---- the TLB ---- */

static void drop_page(uint64_t *e, uint64_t va)         /* *e invalid, and nowhere remembered */
{
    uint64_t table = V2P(e) & ~0x7FFUL;
    __asm__ volatile (".insn rre, 0xb2210000, %0, %1" : : "a"(table), "a"(va & ~0xFFFUL) : "cc", "memory");
}

static void drop_segments(uint64_t *e, uint64_t va)     /* a pair of them */
{
    uint64_t table = V2P(e) & ~0x3FFFUL;
    va &= ~(HUGE_SIZE - 1);
    for (int i = 0; i < 2; i++, va += 1UL << 20)
        __asm__ volatile (".insn rrf, 0xb98e0000, %0, %1, %%r0, 0" : : "a"(table), "a"(va) : "cc", "memory");
}

static void drop_space(uint64_t asce)   /* all of one, everywhere */
{
    __asm__ volatile (".insn rrf, 0xb98e0000, %%r0, %0, %1, 0" : : "a"(0x800UL), "a"(asce) : "cc", "memory");
}

void tlb_poll(void) { }
void bkl_taken(void) { }
void vm_code_written(uint64_t pa, uint64_t n) { (void)pa; (void)n; }    /* (fetches see every store) */

void vm_switch(uint64_t pml4)
{
    /* (the TLB's entries know their space: nothing to drop) */
    uint64_t asce = (pml4 == vm_kernel_pml4() ? image_phys(empty_r3) : pml4) | ASCE_USER;
    __asm__ volatile ("lctlg %%c1, %%c1, %0\n\tlctlg %%c7, %%c7, %0" : : "Q"(asce) : "memory");
    this_cpu->cr3 = pml4;
}

/* ---- tables ---- */

/* Tables of 2048 entries: 16 KiB, aligned; taken several at a time and kept
   from then on, unused ones in a list by their first word */
#define BIG 16384UL
#define EARLY_BIG 8
static uint8_t early_big[EARLY_BIG][BIG] __attribute__((aligned(16384)));
static uint64_t big_free;               /* physical; 0: none */

static void *at(uint64_t pa) { return P2V(pa); }

static uint64_t big_alloc(uint64_t empty)       /* physical; every entry empty; 0: no memory */
{
    static int early;
    uint64_t pa = big_free;
    if (pa) {
        big_free = *(uint64_t *)at(pa);
    } else if (!vm_up) {
        if (early == EARLY_BIG)
            return 0;
        pa = image_phys(early_big[early++]);
    } else {
        int n = 8;
        while (n && !(pa = frames_alloc_contig((uint64_t)n * BIG / PAGE_SIZE, BIG)))
            n /= 2;
        if (!pa)
            return 0;
        page_tables += (uint64_t)n * BIG / PAGE_SIZE;
        for (int i = 1; i < n; i++) {
            *(uint64_t *)at(pa + (uint64_t)i * BIG) = big_free;
            big_free = pa + (uint64_t)i * BIG;
        }
    }
    uint64_t *t = at(pa);
    for (int i = 0; i < 2048; i++)
        t[i] = empty;
    return pa;
}

static void big_give(uint64_t pa)
{
    *(uint64_t *)at(pa) = big_free;
    big_free = pa;
}

static uint64_t pages_alloc(void)       /* two page tables; 0: no memory */
{
    uint64_t pa = frame_alloc();
    if (!pa)
        return 0;
    page_tables++;
    uint64_t *t = at(pa);
    for (int i = 0; i < 512; i++)
        t[i] = PG_INVALID;
    return pa;
}

static void give_pages(uint64_t *seg, uint64_t pa)      /* to a pair of segments */
{
    __asm__ volatile ("bcr 14, %%r0" : : : "memory");      /* (the table before it) */
    seg[0] = pa;
    seg[1] = pa + 2048;
}

/* the pair of segment entries for va (tables above made if create); 0: none */
static uint64_t *walk_seg(uint64_t pml4, uint64_t va, int create)
{
    uint64_t *r3;
    if (pml4 == vm_kernel_pml4()) {
        if (va < VMALLOC_BASE || va >= IOMAP_BASE + IOMAP_SIZE)
            return 0;                   /* (the direct map is not walked) */
        uint64_t *e = &kernel_r2[va >> 42 & 2047];
        if (*e & TBL_INVALID) {
            uint64_t t = create ? big_alloc(RTE_THIRD | TBL_INVALID) : 0;
            if (!t)
                return 0;
            *e = t | RTE_SECOND | RTE_LEN;
        }
        r3 = at(*e & ~0xFFFUL);
    } else {
        if (va >= USER_TOP)
            return 0;
        r3 = at(pml4);
    }
    uint64_t *e = &r3[va >> 31 & 2047];
    if (*e & TBL_INVALID) {
        uint64_t t = create ? big_alloc(TBL_INVALID) : 0;
        if (!t)
            return 0;
        *e = t | RTE_THIRD | RTE_LEN;
    }
    return (uint64_t *)at(*e & ~0xFFFUL) + (va >> 20 & 2046);
}

static int is_user(uint64_t pml4, uint64_t va)
{
    return va < USER_TOP && pml4 != vm_kernel_pml4();
}

/* ---- huge pages, as arch/common/vm.c's ---- */

#define SPLIT_RESERVE 16
static uint64_t split_reserve[SPLIT_RESERVE];
static int nreserve;

static uint64_t block_pa(uint64_t e) { return e & ~0xFFFFFUL; }

static uint64_t block_flags(uint64_t e) /* as mm/vm.h's, with the pair's address */
{
    return block_pa(e) | PTE_P | (e & TBL_PROTECT ? 0 : PTE_W) | (e & S_USER ? PTE_U : 0) | (e & TBL_NOEXEC ? PTE_NX : 0);
}

static void give_block(uint64_t *seg, uint64_t pa, uint64_t flags)
{
    uint64_t e = leaf(pa, flags, 1, TBL_INVALID) | TBL_LARGE;
    seg[0] = e;
    seg[1] = e + (1UL << 20);
}

static int split(uint64_t *seg, uint64_t va)
{
    uint64_t t = nreserve ? split_reserve[--nreserve] : frame_alloc();
    if (!t)
        return -1;
    page_tables++;
    uint64_t f = block_flags(seg[0]), *pt = at(t);
    for (uint64_t i = 0; i < 512; i++)
        pt[i] = leaf(PTE_ADDR(f) + i * PAGE_SIZE, f, 1, PG_INVALID);
    drop_segments(seg, va);
    give_pages(seg, t);
    huge_pages--;
    return 0;
}

int vm_map_huge(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    if (((va | pa) & (HUGE_SIZE - 1)) || !is_user(pml4, va) || !facility(8))     /* (no large segments: QEMU's emulated CPUs) */
        return -1;
    while (nreserve < SPLIT_RESERVE) {
        uint64_t t = frame_alloc();
        if (!t)
            break;
        split_reserve[nreserve++] = t;
    }
    uint64_t *seg = nreserve < SPLIT_RESERVE / 2 ? 0 : walk_seg(pml4, va, 1);
    if (!seg || is_block(seg[0]))
        return -1;
    if (is_table(seg[0])) {             /* a table left empty (after munmap): freed */
        uint64_t t = seg[0] & ~0x7FFUL, *pt = at(t);
        for (int i = 0; i < 512; i++)
            if (pt[i] != PG_INVALID)
                return -1;          /* (a page, or one put out to swap) */
        drop_segments(seg, va);
        frame_free(t);
        page_tables--;
    }
    give_block(seg, pa, flags);
    huge_pages++;
    return 0;
}

int vm_is_huge(uint64_t pml4, uint64_t va)
{
    uint64_t *seg = is_user(pml4, va) ? walk_seg(pml4, va, 0) : 0;
    return seg && is_block(seg[0]);
}

uint64_t vm_unmap_huge(uint64_t pml4, uint64_t va)
{
    if ((va & (HUGE_SIZE - 1)) || !vm_is_huge(pml4, va))
        return 0;
    uint64_t *seg = walk_seg(pml4, va, 0), pa = block_pa(seg[0]);
    drop_segments(seg, va);
    seg[0] = seg[1] = TBL_INVALID;
    huge_pages--;
    return pa;
}

/* ---- pages ---- */

/* the entry for va (its table made if create; a huge page split if
   splitting, else it has none) */
static uint64_t *walk(uint64_t pml4, uint64_t va, int create, int splitting)
{
    uint64_t *seg = walk_seg(pml4, va, create);
    if (!seg)
        return 0;
    if (is_block(seg[0])) {
        if (!splitting)
            return 0;
        if (split(seg, va) < 0) {
            static int said;
            if (!said++)
                kprintf("vm: no memory to split a huge page (%#lx)\n", (unsigned long)va);
            return 0;
        }
    } else if (!is_table(seg[0])) {
        uint64_t t = create ? pages_alloc() : 0;
        if (!t)
            return 0;
        give_pages(seg, t);
    }
    return (uint64_t *)at(seg[0] & ~0x7FFUL) + (va >> 12 & 511);
}

/* the zero page is never writable through a user's map (ticket 0109) */
static uint64_t kept_ro(uint64_t pa, uint64_t flags)
{
    return pa == frame_kept && pa && (flags & PTE_U) ? flags & ~PTE_W : flags;
}

int vm_map(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    uint64_t *e = walk(pml4, va, 1, 1);
    if (!e)
        return -1;
    if (!(*e & PG_INVALID))
        drop_page(e, va);
    *e = leaf(pa, kept_ro(pa, flags), is_user(pml4, va), PG_INVALID);
    return 0;
}

uint64_t vm_unmap(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0, 1);
    if (!e || !(*e & S_THERE))
        return 0;
    uint64_t pa = *e & ~0xFFFUL;
    if (!(*e & PG_INVALID))
        drop_page(e, va);
    *e = PG_INVALID;
    return pa;
}

int vm_protect(uint64_t pml4, uint64_t va, uint64_t flags)
{
    uint64_t *e = walk(pml4, va, 0, 1);
    if (!e && vm_is_huge(pml4, va)) {
        /* no memory to split it: the whole 2 MiB made no more than both
           allow; a fault after gives the rest back, page by page */
        uint64_t *seg = walk_seg(pml4, va, 0), f = block_flags(seg[0]);
        if (!(seg[0] & TBL_INVALID))
            drop_segments(seg, va);
        give_block(seg, PTE_ADDR(f), (f & flags & (PTE_W | PTE_U)) | ((f | flags) & PTE_NX));
        return 1;
    }
    if (!e || !(*e & S_THERE))
        return 0;
    uint64_t pa = *e & ~0xFFFUL;
    if (!(*e & PG_INVALID))
        drop_page(e, va);
    *e = leaf(pa, kept_ro(pa, flags), is_user(pml4, va), PG_INVALID);
    return 1;
}

uint64_t vm_entry(uint64_t pml4, uint64_t va)
{
    if (vm_is_huge(pml4, va))
        return block_flags(walk_seg(pml4, va, 0)[0]) + (va & (HUGE_SIZE - 1) & ~0xFFFUL);
    uint64_t *e = walk(pml4, va, 0, 0);
    return e ? page_flags(*e) : 0;
}

uint64_t vm_lookup(uint64_t pml4, uint64_t va)
{
    uint64_t e = vm_entry(pml4, va);
    return e & PTE_P ? PTE_ADDR(e) : 0;
}

static int is_soft(uint64_t e) { return (e & (PG_SOFT | S_THERE)) == PG_SOFT; }

/* The first entry in [va, end) with a page, or (soft) a swap entry; or end */
static uint64_t next(uint64_t pml4, uint64_t va, uint64_t end, int soft)
{
    uint64_t stop = end < USER_TOP ? end : USER_TOP, *r3 = at(pml4);
    va &= ~0xFFFUL;
    while (va < stop) {
        if (r3[va >> 31 & 2047] & TBL_INVALID) {
            va = ((va >> 31) + 1) << 31;
            continue;
        }
        uint64_t *seg = walk_seg(pml4, va, 0);
        if (is_block(seg[0]) && !soft)
            return va;                  /* (each of its pages is mapped) */
        if (!is_table(seg[0])) {
            va = (va & ~(HUGE_SIZE - 1)) + HUGE_SIZE;
            continue;
        }
        uint64_t e = *((uint64_t *)at(seg[0] & ~0x7FFUL) + (va >> 12 & 511));
        if (soft ? is_soft(e) : (e & S_THERE) != 0)
            return va;
        va += PAGE_SIZE;
    }
    return end;
}

uint64_t vm_next(uint64_t pml4, uint64_t va, uint64_t end) { return next(pml4, va, end, 0); }
uint64_t vm_next_soft(uint64_t pml4, uint64_t va, uint64_t end) { return next(pml4, va, end, 1); }

int vm_set_soft(uint64_t pml4, uint64_t va, uint64_t val)
{
    if (val >> 40)
        return -1;
    uint64_t *e = walk(pml4, va, val != 0, 0);
    if (!e)
        return val ? -1 : 0;
    if (*e & S_THERE)
        return -1;
    *e = val ? val << 12 | PG_SOFT : PG_INVALID;
    return 0;
}

uint64_t vm_get_soft(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0, 0);
    return e && is_soft(*e) ? *e >> 12 : 0;
}

/* Used since last asked? The CPU's reference bits are a frame's, in its
   storage key; here the asking makes the entry invalid (S_USER says still
   whose it is), and the fault makes it valid again. */
int vm_young(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0, 0);
    if (!e || !(*e & S_THERE) || (*e & PG_INVALID))
        return 0;
    drop_page(e, va);
    return 1;
}

void vm_used(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0, 0);
    if (e && (*e & (S_THERE | S_USER)) == (S_THERE | S_USER) && (*e & PG_INVALID))
        *e &= ~PG_INVALID;
}

/* ---- address spaces ---- */

uint64_t vm_create(void)
{
    return big_alloc(RTE_THIRD | TBL_INVALID);
}

void vm_destroy(uint64_t pml4)
{
    if (this_cpu->cr3 == pml4)
        vm_switch(vm_kernel_pml4());
    tlb_release(pml4);
    drop_space(pml4 | ASCE_USER);
    uint64_t *r3 = at(pml4);
    for (int i = 0; i < 2048; i++) {
        if (r3[i] & TBL_INVALID)
            continue;
        uint64_t t = r3[i] & ~0xFFFUL, *seg = at(t);
        for (int k = 0; k < 2048; k += 2) {
            if (is_block(seg[k])) {
                frames_free_huge(block_pa(seg[k]));
                huge_pages--;
            } else if (is_table(seg[k])) {
                uint64_t p = seg[k] & ~0x7FFUL, *pt = at(p);
                for (int j = 0; j < 512; j++)
                    if (pt[j] & S_THERE)
                        frame_free(pt[j] & ~0xFFFUL);
                frame_free(p);
                page_tables--;
            }
        }
        big_give(t);
    }
    big_give(pml4);
}

/* ---- changes in batches: each is done when it is made ---- */

void tlb_defer_begin(void) { }
void tlb_defer_end(void) { }
void tlb_defer_now(void) { }
void frame_free_flushed(uint64_t pa) { if (pa) frame_free(pa); }
void frames_free_huge_flushed(uint64_t pa) { frames_free_huge(pa); }

/* ---- the kernel's own maps ---- */

/* The direct map by pages: the tables for what boot.S has not mapped go
   behind the image and the initramfs, and that RAM is no longer the
   allocator's */
static void map_small(uint64_t top, uint64_t nx)
{
    const uint64_t MB = 1UL << 20;
    extern char _end[];
    uint64_t at_pa = image_phys(_end), n = (top + MB - 1) / MB;
    for (int i = 0; i < boot.nmods; i++)
        if (boot.mods[i].end > at_pa)
            at_pa = boot.mods[i].end;
    at_pa = (at_pa + MB - 1) & ~(MB - 1);
    if (n <= EARLY_MIB)
        return;
    uint64_t need = PAGE_ROUND_UP((n - EARLY_MIB) * 2048);
    if (at_pa + need > top || top <= at_pa)
        panic("no room for the memory's page tables");
    uint64_t *second = n > 2048 ? at(big_alloc(TBL_INVALID)) : 0;
#define SEG(m) (*((m) < 2048 ? &direct_seg[m] : &second[(m) - 2048]))
    for (uint64_t m = at_pa / MB, k = 0; m * MB < at_pa + need; m++) {  /* the tables' own MiBs first */
        if (!(SEG(m) & TBL_INVALID))
            continue;
        for (uint64_t j = 0; j < 256; j++)
            early_pt[EARLY_MIB + k][j] = (m * MB + j * PAGE_SIZE) | nx;
        SEG(m) = image_phys(early_pt[EARLY_MIB + k++]);
        if (m >= 2048)
            direct_r3[1] = V2P(second) | RTE_THIRD | RTE_LEN;
    }
    for (uint64_t m = EARLY_MIB, t = at_pa; m < n; m++, t += 2048) {
        if (!(SEG(m) & TBL_INVALID))
            continue;
        uint64_t *pt = at(t);
        for (uint64_t j = 0; j < 256; j++)
            pt[j] = (m * MB + j * PAGE_SIZE) | nx;
        SEG(m) = t;
    }
    if (second)
        direct_r3[1] = V2P(second) | RTE_THIRD | RTE_LEN;
    page_tables += need / PAGE_SIZE;
    boot.mmap[0].len = at_pa;           /* (it was one piece: setup.c) */
    boot.mmap[1] = (struct boot_region){ at_pa + need, top - at_pa - need, 1 };
    boot.nmmap = 2;
}

/* RAM past the first 2 GiB (bootmap.c has those) into the direct map: by 2 GiB
   where the CPU can, else by the MiB; what there is no table for is no RAM */
void vm_map_ram(void)
{
    const uint64_t R3 = 2UL << 30;
    nx_supported = facility(130);
    uint64_t nx = nx_supported ? TBL_NOEXEC : 0;
    int k = 0;
    if (!facility(8)) {
        uint64_t top = boot.mmap[0].len & ~((1UL << 20) - 1);
        if (top > SMALL_MAX) {
            kprintf("rainyday: a CPU without large pages: only 4096 of %llu MiB used\n", (unsigned long long)top >> 20);
            top = SMALL_MAX;
        }
        boot.mmap[0].len = top;
        map_small(top, nx);
        return;
    }
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len;
        if (hi > RAM_SIZE)
            hi = RAM_SIZE;
        for (uint64_t a = lo & ~(R3 - 1); a < hi; a += R3) {
            uint64_t *e = &direct_r3[a >> 31];
            if (!(*e & TBL_INVALID))
                continue;
            if (facility(78)) {
                *e = a | RTE_THIRD | TBL_LARGE | nx;
                continue;
            }
            uint64_t t = big_alloc(TBL_INVALID), *seg = at(t);
            if (!t) {
                kprintf("rainyday: RAM from %llu MiB on not used: too few early tables\n", (unsigned long long)a >> 20);
                hi = a;
                break;
            }
            for (uint64_t m = 0; m < 2048; m++)
                seg[m] = (a + (m << 20)) | TBL_LARGE | nx;
            *e = t | RTE_THIRD | RTE_LEN;
        }
        if (lo < hi) {
            boot.mmap[k].addr = lo;
            boot.mmap[k].len = hi - lo;
            boot.mmap[k++].type = boot.mmap[i].type;
        }
    }
    boot.nmmap = k;
}

/* ktest=imagewx: the image as bootmap.c mapped it (it is in the direct map,
   and nowhere else): every page of it */
int vm_image_wx_ok(void)
{
    extern char _start[], _etext[], __data_start[], _end[];
    uint64_t nx = nx_supported ? PG_NOEXEC : 0;
    for (uint64_t pa = image_phys(_start); pa < image_phys(_end); pa += PAGE_SIZE) {
        uint64_t seg = direct_seg[pa >> 20];
        if (!is_table(seg))
            return 0;
        uint64_t e = ((uint64_t *)at(seg & ~0x7FFUL))[pa >> 12 & 255];
        uint64_t want = pa < image_phys(_etext) ? PG_PROTECT : pa < image_phys(__data_start) ? PG_PROTECT | nx : nx;
        if (e != (pa | want))
            return 0;
    }
    return 1;
}

uint64_t arch_direct_map(uint64_t top) { return top < DIRECT_MAP_SIZE ? DIRECT_MAP_SIZE : top; }

static uint64_t iomap_next = IOMAP_BASE;

void *ioremap(uint64_t pa, uint64_t size)       /* (no device has any) */
{
    uint64_t first = PAGE_ROUND_DOWN(pa), end = PAGE_ROUND_UP(pa + size), va = iomap_next;
    if (va + (end - first) > IOMAP_BASE + IOMAP_SIZE)
        return 0;
    for (uint64_t a = first; a < end; a += PAGE_SIZE, va += PAGE_SIZE)
        if (vm_map(vm_kernel_pml4(), va, a, PTE_W | PTE_NX) < 0)
            return 0;
    void *r = (void *)(iomap_next + (pa - first));
    iomap_next = va;
    return r;
}

void *ioremap_wc(uint64_t pa, uint64_t size) { return ioremap(pa, size); }

void vm_init(void)
{
    vm_up = 1;
    vm_switch(vm_kernel_pml4());
}

/* ---- one word of a program's, whole (uaccess.S has the rest): MVCOS does
   not promise that, so the kernel's own address of the page is used, the
   big lock keeping it where it is ---- */

long get_user_u32_raw(uint32_t *dst, const uint32_t *src);
long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv, uint32_t *seen);

static uint32_t *word_at(uint64_t va, int write)
{
    uint64_t need = PTE_P | PTE_U | (write ? PTE_W : 0);
    if (va & 3)
        return 0;
    for (int tries = 0; tries < 3; tries++) {
        uint64_t e = vm_entry(current->mm->pml4, va);
        if ((e & need) == need)
            return (uint32_t *)((uint8_t *)at(PTE_ADDR(e)) + (va & 0xFFF));
        int r = uvm_fault(current, va, write);
        if (r == -ENOMEM && oom_kill() && !oom_victim(current->tgid)) {
            yield();
            tries = 0;
        } else if (r) {
            return 0;
        }
    }
    return 0;
}

long get_user_u32_raw(uint32_t *dst, const uint32_t *src)
{
    const uint32_t *p = word_at((uint64_t)src, 0);
    if (!p)
        return -EFAULT;
    *dst = __atomic_load_n(p, __ATOMIC_RELAXED);
    return 0;
}

long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv, uint32_t *seen)
{
    uint32_t *p = word_at((uint64_t)uaddr, 1);
    if (!p)
        return -EFAULT;
    __atomic_compare_exchange_n(p, &old, nv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    *seen = old;
    return 0;
}

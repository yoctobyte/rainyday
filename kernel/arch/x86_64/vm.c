/* Rainyday: 4-level page tables. Kernel half shared, user half per process. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../lib/string.h"
#include "x86.h"
#include "../../panic.h"
#include "../../spin.h"
#include "../../kprintf.h"
#include "asm/smp.h"

extern uint64_t boot_pml4[512];         /* boot.S, in the kernel image */

#define KERNEL_IMAGE_TO_PHYS(va) image_phys(va)

uint64_t vm_kernel_pml4(void)
{
    return KERNEL_IMAGE_TO_PHYS(boot_pml4);
}

void kpti_user_flush(void);
static inline void invlpg(uint64_t va)
{
    __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
    kpti_user_flush();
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
extern int nx_supported;                /* (below: vm_detect_nx) */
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
    uint64_t nx = nx_supported ? PTE_NX : 0;    /* (it runs nothing: 0194; cpu_init has looked by now) */
    for (uint64_t pa = DIRECT_MAP_SIZE; pa < top; pa += GB) {
        uint64_t va = DIRECT_MAP + pa;
        uint64_t *slot = &boot_pml4[(va >> 39) & 511];
        if (!(*slot & PTE_P))
            *slot = V2P(pmm_early_alloc(PAGE_SIZE)) | PTE_P | PTE_W;
        uint64_t *e = (uint64_t *)P2V(PTE_ADDR(*slot)) + ((va >> 30) & 511);
        if (gb_pages) {
            *e = pa | PTE_P | PTE_W | PTE_PS | nx;
            continue;
        }
        uint64_t *pd = pmm_early_alloc(PAGE_SIZE);
        for (int i = 0; i < 512; i++)
            pd[i] = (pa + ((uint64_t)i << 21)) | PTE_P | PTE_W | PTE_PS | nx;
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

/* (the direct map past RAM is not cached; combining is a program's mapping's alone) */
void *ioremap_wc(uint64_t pa, uint64_t size) { return ioremap(pa, size); }
/* ---- KPTI (0163) ----
   With pti=on each process has two top tables in a row, 8 KiB aligned:
   the kernel's (its user half and the whole kernel) and, 4 KiB above, the
   one user mode runs on: the same user half (its PML4 entries copied as
   they are made: walk, walk_pd) and of the kernel only kpti_upper, the
   pages entry.S needs before it switches (cpu.c's list). entry.S switches
   by CR3's bit 12. The kernel maps nothing global, so a switch flushes the
   TLB: no PCID yet. */
extern uint8_t kpti_area[MAXCPU][4096];
extern uint8_t ist_stack[];
extern uint8_t kpti_tables[];
extern const uint64_t kpti_tables_size;
extern char entry_text_start[], entry_text_end[];
int cpu_pti_wanted(void);
int cpu_nopcid(void);
extern int nx_supported;
#define KPTI_ON_BYTE 40
#define kpti_on (kpti_area[0][KPTI_ON_BYTE])
#define kpti_pcid (kpti_area[0][42])     /* (entry.S's KPTI_PCID) */
#define KPTI_CPU_PCIDE 48               /* (each CPU's page: CR4.PCIDE on here) */
#define CR3_NOFLUSH (1UL << 63)
#define CR4_PCIDE (1UL << 17)

/* PCID (with KPTI): the kernel's tables run as PCID 1, the user's as 2, so
   a switch between them keeps both's TLB entries (the no-flush bit). A
   process switch flushes 1 (vm_switch's write) and has the next way out
   flush 2; so does anything that drops a mapping of user memory here
   (invlpg, a shootdown): invlpg reaches only the PCID loaded. */
void kpti_user_flush(void)
{
    if (kpti_on && kpti_pcid)
        ((uint64_t *)kpti_area[cpu_index()])[3] &= ~CR3_NOFLUSH;     /* (entry.S's KPTI_UCR3) */
}
static uint64_t kpti_upper[256];        /* the user tables' PML4 entries 256..511 */

static uint64_t *kpti_table(uint64_t *e)
{
    if (!(*e & PTE_P)) {
        uint64_t t = frame_alloc();
        if (!t)
            panic("kpti: no memory for its tables");
        page_tables++;
        *e = t | PTE_P | PTE_W;
    }
    return P2V(PTE_ADDR(*e));
}

static void kpti_map(uint64_t *pml4, uint64_t va, uint64_t len, uint64_t flags)
{
    for (uint64_t v = va & ~0xFFFUL; v < va + len; v += 4096) {
        uint64_t pa = vm_lookup(vm_kernel_pml4(), v);
        if (!pa)
            panic("kpti: a page it needs is not mapped");
        uint64_t *pdpt = kpti_table(&pml4[(v >> 39) & 511]);
        uint64_t *pd = kpti_table(&pdpt[(v >> 30) & 511]);
        uint64_t *pt = kpti_table(&pd[(v >> 21) & 511]);
        pt[(v >> 12) & 511] = (pa & ~0xFFFUL) | PTE_P | flags;
    }
}

/* hibernation's resume (suspend.c): the direct map's page holding pa runs
   code, for the one jump into the stub copied there. Since 0194 the direct
   map runs nothing; the stub's first instruction leaves this map for the
   resume's own tables, and nothing comes back to it. */
void vm_direct_exec(uint64_t pa)
{
    uint64_t va = (uint64_t)P2V(pa);
    uint64_t *t = P2V(PTE_ADDR(read_cr3()));
    for (int shift = 39;; shift -= 9) {
        uint64_t *e = &t[(va >> shift) & 511];
        *e &= ~PTE_NX;
        if (shift == 12 || (*e & PTE_PS))
            break;
        t = P2V(PTE_ADDR(*e));
    }
    invlpg(va);
}

static void kpti_build(void)
{
    uint64_t root = frame_alloc();
    if (!root)
        panic("kpti: no memory for its tables");
    uint64_t *t = P2V(root);
    uint64_t nx = nx_supported ? PTE_NX : 0;
    kpti_map(t, (uint64_t)entry_text_start, (uint64_t)(entry_text_end - entry_text_start), 0);
    kpti_map(t, (uint64_t)kpti_area, sizeof kpti_area, PTE_W | nx);
    kpti_map(t, (uint64_t)kpti_tables, kpti_tables_size, PTE_W | nx);  /* IDT, the GDTs (cpu.c) */
    kpti_map(t, (uint64_t)ist_stack, (uint64_t)MAXCPU * 3 * 4096, PTE_W | nx);
    for (int i = 256; i < 512; i++)
        kpti_upper[i - 256] = t[i];
    frame_free(root);                   /* (the top table only: its lower levels stay, shared) */
    page_tables--;
}

/* the user tables' copy of a user-half PML4 entry made in pml4 */
static void kpti_mirror(uint64_t pml4, int i)
{
    if (kpti_on && pml4 != vm_kernel_pml4() && i < 256)
        ((uint64_t *)P2V(pml4 + 4096))[i] = ((uint64_t *)P2V(pml4))[i];
}

void vm_switch(uint64_t pml4)
{
    int c = cpu_index();
    uint64_t *slot = (uint64_t *)kpti_area[c];
    if (kpti_pcid && !kpti_area[c][KPTI_CPU_PCIDE]) {
        uint64_t cr4 = read_cr4();      /* (CR3's PCID is still 0 here: allowed) */
        if (!(cr4 & CR4_PCIDE))
            write_cr4(cr4 | CR4_PCIDE);
        kpti_area[c][KPTI_CPU_PCIDE] = 1;
    }
    uint64_t k = kpti_pcid ? pml4 | 1 : pml4;
    this_cpu->cr3 = pml4;               /* (before the load, fenced: a shooter that changed pml4's entries
                                           then saw the old value would skip this CPU, 0192 n) */
    if (FINE_LOCKS)
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    write_cr3(k);                       /* (no no-flush bit: the last process's PCID 1 entries go) */
    slot[2] = kpti_pcid ? k | CR3_NOFLUSH : k;          /* KPTI_KCR3: entering keeps them */
    slot[3] = (pml4 + 4096) | (kpti_pcid ? 2 : 0);      /* KPTI_UCR3: the first way out flushes PCID 2 */
}

uint64_t vm_create(void)
{
    if (!kpti_on && cpu_pti_wanted()) {
        kpti_build();
        ((uint64_t *)kpti_area[0])[4] = vm_kernel_pml4();      /* (entry.S's KPTI_BOOTCR3) */
        uint32_t r[4];
        cpuid(1, 0, r);
        kpti_pcid = (r[2] & (1u << 17)) && !cpu_nopcid();
        kpti_on = 1;
        kprintf("rainyday: KPTI on (pti=on): user mode runs on tables with only the entry pages of the kernel%s\n",
                kpti_pcid ? ", PCID 1 and 2" : ", no PCID");
    }
    uint64_t pml4 = kpti_on ? frames_alloc_contig(2, 8192) : frame_alloc();
    if (!pml4)
        return 0;
    page_tables += kpti_on ? 2 : 1;
    uint64_t *dst = P2V(pml4);
    for (int i = 256; i < 512; i++)
        dst[i] = boot_pml4[i];
    if (kpti_on) {
        uint64_t *u = P2V(pml4 + 4096);
        for (int i = 256; i < 512; i++)
            u[i] = kpti_upper[i - 256];
    }
    return pml4;
}

/* ---- transparent huge pages (ticket 0107) ----
   A program's 2 MiB page is one page-directory entry (PS) over 512 frames
   in a row, each holding the reference a 4 KiB entry would: so freeing,
   copy on write, pins and the frame counts stay per 4 KiB page, and a huge
   entry is split into a table of 512 entries (the same frames and flags)
   by anything that changes one 4 KiB page of it (vm_map, vm_unmap,
   vm_protect). Reading (vm_entry, vm_lookup, vm_next) sees through it as
   512 pages. A split needs a frame for the table: a few are kept aside
   (split_reserve), filled before a huge page is made, so a split in
   munmap or mprotect does not fail for want of memory. */
static void shoot_or_note(uint64_t pml4);
#define HUGE (2UL << 20)
#define SPLIT_RESERVE 16
static uint64_t split_reserve[SPLIT_RESERVE];
static int nreserve;
uint64_t huge_pages;                    /* huge entries in programs' tables (meminfo's AnonHugePages) */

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

/* a huge entry made a table of 512 (the same frames, flags, accessed and
   dirty bits); -1: no frame for it */
static int split(uint64_t pml4, uint64_t *pde, uint64_t va)
{
    uint64_t t = nreserve ? split_reserve[--nreserve] : frame_alloc();
    if (!t)
        return -1;
    page_tables++;
    uint64_t base = *pde & 0x000FFFFFFFE00000UL;
    uint64_t fl = *pde & (PTE_P | PTE_W | PTE_U | PTE_PWT | PTE_PCD | (1UL << 5) | (1UL << 6) | PTE_NX);
    uint64_t *pt = P2V(t);
    for (int i = 0; i < 512; i++)
        pt[i] = (base + (uint64_t)i * PAGE_SIZE) | fl;
    *pde = t | PTE_P | PTE_W | PTE_U;
    huge_pages--;
    invlpg(va & ~(HUGE - 1));           /* (the 2 MiB translation: one invlpg anywhere in it) */
    shoot_or_note(pml4);
    return 0;
}

/* the page-directory entry for va (tables above made if create); 0: none */
static uint64_t *walk_pd(uint64_t pml4, uint64_t va, int create)
{
    if (va >= USER_TOP)
        return 0;
    uint64_t *table = P2V(pml4);
    for (int shift = 39; shift > 21; shift -= 9) {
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
            *e = t | PTE_P | PTE_W | PTE_U;
            if (shift == 39)
                kpti_mirror(pml4, (int)((va >> 39) & 511));
        }
        table = P2V(PTE_ADDR(*e));
    }
    return &table[(va >> 21) & 511];
}

/* a huge page at va (2 MiB aligned) of the 512 frames from pa (2 MiB
   aligned, each with the reference its mapping holds): 0; -1 if the slot
   holds pages already, or no memory for the tables or the split reserve */
int vm_map_huge(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    if ((va | pa) & (HUGE - 1))
        return -1;
    if (reserve_fill() < SPLIT_RESERVE / 2)
        return -1;
    if (!nx_supported)
        flags &= ~PTE_NX;
    uint64_t *pde = walk_pd(pml4, va, 1);
    if (!pde)
        return -1;
    if (*pde & PTE_P) {
        if (*pde & PTE_PS)
            return -1;
        uint64_t *pt = P2V(PTE_ADDR(*pde));     /* a table left empty (after munmap): freed */
        for (int i = 0; i < 512; i++)
            if (pt[i])
                return -1;
        frame_free(PTE_ADDR(*pde));
        page_tables--;
        *pde = 0;
        invlpg(va);
        shoot_or_note(pml4);            /* (no CPU walks the old table after) */
    }
    *pde = pa | flags | PTE_P | PTE_PS;
    huge_pages++;
    return 0;
}

/* 1: va is in a huge page */
int vm_is_huge(uint64_t pml4, uint64_t va)
{
    uint64_t *pde = walk_pd(pml4, va, 0);
    return pde && (*pde & (PTE_P | PTE_PS)) == (PTE_P | PTE_PS);
}

/* the huge page at va (2 MiB aligned) unmapped whole: its first frame (the
   caller frees the 512), or 0 if va is not one */
uint64_t vm_unmap_huge(uint64_t pml4, uint64_t va)
{
    uint64_t *pde = walk_pd(pml4, va, 0);
    if (!pde || (va & (HUGE - 1)) || (*pde & (PTE_P | PTE_PS)) != (PTE_P | PTE_PS))
        return 0;
    uint64_t base = *pde & 0x000FFFFFFFE00000UL;
    *pde = 0;
    huge_pages--;
    invlpg(va);
    shoot_or_note(pml4);
    return base;
}

/* The entry for va at the last level, creating tables on the way if asked.
   A program's space: only its user half (the kernel half is shared by all
   and changed only through the kernel's own, ioremap and vmalloc). A large
   page is not a table: no entry (ticket 0019); a program's huge page is
   split when split is asked (a change to one of its pages), else no entry
   either (vm_entry and vm_lookup read it themselves). */
static uint64_t *walk(uint64_t pml4, uint64_t va, int create, int splitting)
{
    if (va >= USER_TOP && pml4 != vm_kernel_pml4())
        return 0;
    uint64_t *table = P2V(pml4);
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t *e = &table[(va >> shift) & 511];
        if ((*e & PTE_PS) && shift == 21 && splitting && va < USER_TOP && pml4 != vm_kernel_pml4() &&
            (*e & PTE_P)) {
            if (split(pml4, e, va) < 0) {
                static int said;
                if (!said++)
                    kprintf("vm: no memory to split a huge page (%#lx)\n", (unsigned long)va);
                return 0;
            }
        }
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
            if (shift == 39)
                kpti_mirror(pml4, (int)((va >> 39) & 511));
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
    uint64_t *e = walk(pml4, va, 1, 1);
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
#define DEFER_HUGE 64
static int defer_depth, n_pml4, n_frames, n_huge;
static uint64_t defer_pml4[DEFER_PML4], defer_frames[DEFER_FRAMES], defer_huge[DEFER_HUGE];

static void defer_flush(void)
{
    for (int i = 0; i < n_pml4; i++)
        tlb_shoot(defer_pml4[i]);
    n_pml4 = 0;
    for (int i = 0; i < n_frames; i++)
        frame_free(defer_frames[i]);
    n_frames = 0;
    for (int i = 0; i < n_huge; i++)
        frames_free_huge(defer_huge[i]);
    n_huge = 0;
}

/* a huge page's 512 frames freed after the shootdown, as frame_free_flushed */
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
    uint64_t *e = walk(pml4, va, 0, 1);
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
            if (!(e & PTE_P))
                break;
            if (e & PTE_PS) {
                if (shift == 21)
                    return va;          /* (a huge page: each of its pages is mapped) */
                break;
            }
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

/* a huge page's entry as its 4 KiB page at va would have it */
static uint64_t huge_entry(uint64_t pml4, uint64_t va)
{
    uint64_t *pde = walk_pd(pml4, va, 0);
    if (!pde || (*pde & (PTE_P | PTE_PS)) != (PTE_P | PTE_PS))
        return 0;
    return ((*pde & 0x000FFFFFFFE00000UL) + (va & (HUGE - 1) & ~0xFFFUL)) | (*pde & ~0x000FFFFFFFFFF000UL & ~PTE_PS);
}

/* The page table entry for va (0: none). */
uint64_t vm_entry(uint64_t pml4, uint64_t va)
{
    uint64_t h = va < USER_TOP && pml4 != vm_kernel_pml4() ? huge_entry(pml4, va) : 0;
    if (h)
        return h;
    uint64_t *e = walk(pml4, va, 0, 0);
    return e ? *e : 0;
}

/* Change the flags of a present page; 0 when there is none. */
int vm_protect(uint64_t pml4, uint64_t va, uint64_t flags)
{
    uint64_t *e = walk(pml4, va, 0, 1);
    if (!e && vm_is_huge(pml4, va)) {
        /* no memory to split it: the whole 2 MiB made no more than both
           allow (a write taken away, never given: copy on write holds;
           a fault after gives the rest back, page by page) */
        uint64_t *pde = walk_pd(pml4, va, 0);
        uint64_t keep = *pde & flags & (PTE_W | PTE_U);
        *pde = (*pde & ~(PTE_W | PTE_U)) | keep | ((flags & PTE_NX) && nx_supported ? PTE_NX : 0);
        invlpg(va);
        shoot_or_note(pml4);
        return 1;
    }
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
        if (level == 2 && (t[i] & PTE_PS)) {    /* a huge page: its 512 frames' references */
            frames_free_huge(t[i] & 0x000FFFFFFFE00000UL);
            huge_pages--;
            continue;
        }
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
    if (kpti_on) {                      /* (its user tables: the shared entries only) */
        frame_free(pml4 + 4096);
        page_tables--;
    }
}

uint64_t vm_lookup(uint64_t pml4, uint64_t va)
{
    uint64_t h = va < USER_TOP && pml4 != vm_kernel_pml4() ? huge_entry(pml4, va) : 0;
    if (h)
        return PTE_ADDR(h);
    uint64_t *e = walk(pml4, va, 0, 0);
    if (!e || !(*e & PTE_P))
        return 0;
    return PTE_ADDR(*e);
}

void vm_code_written(uint64_t pa, uint64_t n) { (void)pa; (void)n; }

/* ---- swapped-out pages (mm/swap.c): a leaf entry not present (P clear,
   which the CPU never reads further) that holds a swap entry's number,
   marked by bit 10 so no other non-present entry reads as one (they are
   all 0 here). The page tables stay; nothing else walks such an entry:
   vm_next, vm_lookup and free_table look at present ones only.
   The number is kept inverted: a CPU with L1TF reads, speculatively, what
   its L1 cache has of the physical address in an entry that is not
   present, so that must be one no RAM has (the top bits all set). */
#define PTE_SOFT   (1ULL << 10)
#define SOFT_MAX   (1ULL << 40)

/* va's entry holds val (nonzero, < 2^40), or none (val 0); tables made if
   needed (a fork's child). -1: no memory for a table, or a page is there */
int vm_set_soft(uint64_t pml4, uint64_t va, uint64_t val)
{
    if (val >= SOFT_MAX)
        return -1;
    uint64_t *e = walk(pml4, va, val != 0, 0);
    if (!e)
        return val ? -1 : 0;
    if (*e & PTE_P)
        return -1;
    *e = val ? ((SOFT_MAX - 1 - val) << 12) | PTE_SOFT : 0;
    return 0;
}

uint64_t vm_get_soft(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0, 0);
    if (!e || (*e & PTE_P) || !(*e & PTE_SOFT))
        return 0;
    return SOFT_MAX - 1 - (PTE_ADDR(*e) >> 12);
}

/* the first such entry in [va, end), or end (absent tables stepped over) */
uint64_t vm_next_soft(uint64_t pml4, uint64_t va, uint64_t end)
{
    va = va & ~0xFFFUL;
    uint64_t stop = end < USER_TOP ? end : USER_TOP;
    while (va < stop) {
        uint64_t *table = P2V(pml4);
        int shift = 39;
        for (; shift > 12; shift -= 9) {
            uint64_t e = table[(va >> shift) & 511];
            if (!(e & PTE_P) || (e & PTE_PS))
                break;
            table = P2V(PTE_ADDR(e));
        }
        if (shift == 12) {
            uint64_t e = table[(va >> 12) & 511];
            if (!(e & PTE_P) && (e & PTE_SOFT))
                return va;
        }
        uint64_t step = 1UL << shift;
        uint64_t next = (va & ~(step - 1)) + step;
        if (next <= va)
            break;
        va = next;
    }
    return end;
}

/* the page at va used since last asked (the accessed bit, cleared): 1; 0:
   not, or no 4 KiB page there. The clearing needs no shootdown: a stale
   translation only makes the page look cold once too often. */
int vm_young(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0, 0);
    if (!e || !(*e & PTE_P))
        return 0;
    if (!(*e & (1ULL << 5)))
        return 0;
    __atomic_fetch_and(e, ~(1ULL << 5), __ATOMIC_RELAXED);
    return 1;
}

/* The kernel image W^X (0194). Its code and read-only data, from
   __executable_start to the page of boot.S's .data (kernel_delta, the
   writable segment's first page: arch/x86_64/image-check.sh holds every
   link to that), are not writable; all else in the kernel window (its
   data, bss, the rest of the 64 MiB) runs nothing. The direct map runs
   nothing at all, and its alias of the code is not writable either: the
   2 MiB pages over it made 4 KiB ones. Once, on the boot CPU, before the
   others start (they share these tables). Without the CPU's no-execute bit
   only the read-only half. */
extern uint64_t boot_pt_kernel[], boot_pd[];
extern char __executable_start[];
extern uint64_t kernel_delta;

static uint64_t ro_start(void) { return (uint64_t)__executable_start; }
static uint64_t ro_end(void) { return (uint64_t)&kernel_delta & ~(PAGE_SIZE - 1); }

void vm_protect_image(void)
{
    uint64_t nx = nx_supported ? PTE_NX : 0;
    uint64_t t0 = ro_start(), t1 = ro_end();
    for (uint64_t i = 0; i < (uint64_t)KIMAGE_PTS * 512; i++) {
        uint64_t va = KERNEL_VMA + i * PAGE_SIZE;
        if (va >= t0 && va < t1)
            boot_pt_kernel[i] &= ~PTE_W;
        else
            boot_pt_kernel[i] |= nx;
    }
    uint64_t p0 = image_phys((void *)t0), p1 = image_phys((void *)t1);
    for (uint64_t i = 0; i < 2048; i++) {              /* boot.S's 0..4 GiB, 2 MiB pages */
        uint64_t base = i << 21;
        if (base + HUGE <= p0 || base >= p1 || !(boot_pd[i] & PTE_PS)) {
            if (boot_pd[i] & PTE_PS)
                boot_pd[i] |= nx;
            continue;
        }
        uint64_t t = frame_alloc();
        if (!t)
            panic("vm_protect_image: out of memory");
        uint64_t *pt = P2V(t), fl = boot_pd[i] & (PTE_P | PTE_W | PTE_PWT | PTE_PCD);
        for (uint64_t j = 0; j < 512; j++) {
            uint64_t pa = base + j * PAGE_SIZE;
            pt[j] = pa | fl | nx;
            if (pa >= p0 && pa < p1)
                pt[j] &= ~PTE_W;
        }
        boot_pd[i] = t | PTE_P | PTE_W;
    }
    write_cr3(read_cr3());
}

/* ktest=imagewx: what vm_protect_image set, as the CPU walks it */
static uint64_t kernel_pte(uint64_t va)
{
    uint64_t *t = P2V(vm_kernel_pml4()), e = 0, fl = PTE_W;
    for (int shift = 39; shift >= 12; shift -= 9) {
        e = t[(va >> shift) & 511];
        if (!(e & PTE_P))
            return 0;
        fl &= e;                                        /* (writable only if every level is) */
        if (shift == 12 || (shift <= 30 && (e & PTE_PS)))
            break;
        t = P2V(PTE_ADDR(e));
    }
    return (e & ~PTE_W) | fl;
}

int vm_image_wx_ok(void)
{
    extern char _end[];
    uint64_t code = (uint64_t)vm_image_wx_ok & ~(PAGE_SIZE - 1);
    uint64_t data = (uint64_t)&kernel_delta, bss = (uint64_t)_end - 8;
    uint64_t c = kernel_pte(code), d = kernel_pte(data), b = kernel_pte(bss);
    uint64_t cd = kernel_pte((uint64_t)P2V(image_phys((void *)code)));
    uint64_t dd = kernel_pte((uint64_t)P2V(image_phys((void *)data)));
    int nx = nx_supported != 0;
    uint64_t hi = kernel_pte(DIRECT_MAP + DIRECT_MAP_SIZE);    /* (past 4 GiB: arch_direct_map's, if RAM goes there) */
    if (hi && nx && !(hi & PTE_NX))
        return 0;
    return c && !(c & PTE_W) && !(c & PTE_NX) &&
           (d & PTE_W) && (!nx || (d & PTE_NX)) && (b & PTE_W) && (!nx || (b & PTE_NX)) &&
           cd && !(cd & PTE_W) && (!nx || (cd & PTE_NX)) && (dd & PTE_W) && (!nx || (dd & PTE_NX));
}

/* the trampoline's tables: the kernel's, and the first GiB identity mapped
   for its real and protected mode steps. Its own tables, not boot.S's
   (those are the direct map's, which runs nothing: 0194). Code runs from
   one page only, the trampoline's (smp.c's TRAMP); that page stays
   writable too, as the CPU sets the accessed bit in the trampoline's GDT
   when its far jump to 64-bit code loads CS, paging already on (a fault
   there has no handler yet: the CPU would reset). The rest is data */
#define TRAMP_PAGE 0x7000
uint64_t vm_tramp_tables(void)
{
    uint64_t pml4 = vm_create(), pdpt = frame_alloc(), pd = frame_alloc(), pt = frame_alloc();
    if (!pml4 || !pdpt || !pd || !pt)
        return 0;                       /* (no trampoline: smp.c says so; a few frames lost) */
    uint64_t *d = P2V(pd), *p = P2V(pdpt), *t = P2V(pt), nx = nx_supported ? PTE_NX : 0;
    memset(p, 0, PAGE_SIZE);
    for (uint64_t i = 0; i < 512; i++) {
        d[i] = (i << 21) | PTE_P | PTE_W | PTE_PS | nx;
        t[i] = (i << 12) | PTE_P | PTE_W | (i << 12 == TRAMP_PAGE ? 0 : nx);
    }
    d[0] = pt | PTE_P | PTE_W;
    p[0] = pd | PTE_P | PTE_W;
    ((uint64_t *)P2V(pml4))[0] = pdpt | PTE_P | PTE_W;
    return pml4;
}

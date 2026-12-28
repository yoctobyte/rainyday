/* Rainyday riscv64: the TLB, the address spaces, the instruction caches, for
   arch/common/vm.c. An SFENCE.VMA and a FENCE.I are the CPU's own: the
   others are reached through the firmware (SBI's RFENCE), which answers
   when they have done it, whatever they run.

   No address space numbers (ASIDs) yet: each switch drops the programs'
   entries, so only the CPUs on a program's tables can have any of its. The
   kernel's entries are global and stay. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../panic.h"
#include "asm/smp.h"
#include "riscv.h"
#include "pt.h"

int pat_wc = 1;                         /* (without Svpbmt the platform's memory types hold: harmless) */

static void fence_other(int i, uint64_t fn, uint64_t lo, uint64_t len)
{
    if (sbi(SBI_RFENCE, fn, 1, (reg_t)cpus[i].hart, (reg_t)lo, (reg_t)len) != 0)
        panic("a remote fence failed (SBI)");
}

/* the other CPUs a fence of pml4 must reach (0: all): each asked by itself,
   as a hart's number may be any */
static void remote(uint64_t pml4, uint64_t fn, uint64_t lo, uint64_t len)
{
    if (ncpu < 2)
        return;
    int me = cpu_index();
    for (int i = 0; i < MAXCPU; i++)
        if (i != me && cpus[i].online && (!pml4 || cpus[i].cr3 == pml4))
            fence_other(i, fn, lo, len);
}

#define RF_FENCE_I 0
#define RF_SFENCE  1
#define ALL        (~0UL)
#define FEW        16                   /* pages: more than so many: everything */

/* what tlb_wait has to do: pml4 (0: several, or the kernel's), [lo, hi) */
static struct { int any, whole; uint64_t pml4, lo, hi; } owed;

void tlb_inval(uint64_t pml4, uint64_t va)
{
    if (pml4 == vm_kernel_pml4())
        pml4 = 0;
    va &= ~0xFFFULL;
    if (!owed.any) {
        owed.any = 1;
        owed.whole = 0;
        owed.pml4 = pml4;
        owed.lo = va;
        owed.hi = va + 4096;
        return;
    }
    if (owed.pml4 != pml4)
        owed.pml4 = 0;
    if (va < owed.lo)
        owed.lo = va;
    if (va + 4096 > owed.hi)
        owed.hi = va + 4096;
}

/* (a page's fence reaches only the last level: tables changed, all of it) */
void tlb_tables(uint64_t pml4, uint64_t va)
{
    tlb_inval(pml4, va);
    owed.whole = 1;
}

void tlb_wait(void)
{
    if (!owed.any)
        return;
    owed.any = 0;
    int all = owed.whole || owed.hi - owed.lo > FEW * 4096;
    if (all)
        sfence_all();
    else
        for (uint64_t va = owed.lo; va < owed.hi; va += 4096)
            sfence_va(va);
    remote(owed.pml4, RF_SFENCE, all ? 0 : owed.lo, all ? ALL : owed.hi - owed.lo);
}

void tlb_all(void)
{
    sfence_all();
    remote(0, RF_SFENCE, 0, ALL);
}

/* What a CPU can do for itself later: a remote fence costs a call of the
   firmware and the other CPU's answer, each. Kernel memory is used, and a
   program entered, only by a CPU that has had the big lock since the change
   (made under it): it fences then, if there was one (bkl_taken). */
static uint32_t maps_made, code_made;   /* counts */
static struct { uint32_t maps, code, pad[14]; } seen[MAXCPU];

void bkl_taken(void)
{
    int me = cpu_index();
    if (seen[me].maps != maps_made) {
        seen[me].maps = maps_made;
        sfence_all();
    }
    if (seen[me].code != code_made) {
        seen[me].code = code_made;
        __asm__ volatile ("fence.i" : : : "memory");
    }
}

/* A CPU may remember that an entry was not valid (without Svvptc). A program
   then faults once more, and trap() fences; the kernel must not */
void tlb_made(uint64_t pml4, uint64_t va)
{
    (void)va;
    if (pml4 == vm_kernel_pml4()) {
        sfence_all();
        seen[cpu_index()].maps = ++maps_made;
    } else {
        __asm__ volatile ("fence w, rw" : : : "memory");
    }
}

/* (at once only where a program may be running) */
void sync_code(uint64_t pa, uint64_t n)
{
    (void)pa; (void)n;
    __asm__ volatile ("fence rw, rw\n\tfence.i" : : : "memory");
    int me = cpu_index();
    seen[me].code = ++code_made;
    for (int i = 0; i < MAXCPU; i++)
        if (i != me && cpus[i].online && cpus[i].cur)
            fence_other(i, RF_FENCE_I, 0, 0);
}

/* ---- the kernel's image W^X (as x86-64's: 0194) ---- */

extern char _start[], _etext[], __data_start[], _end[];
#ifdef ARCH_PTE32
#define IMAGE_WINDOW (32UL << 20)
#else
#define IMAGE_WINDOW (64UL << 20)
#endif
#define BITS __builtin_ctz(PT_ENTRIES)
static struct { int slot; pte_t was; } split[4];        /* the top table's entries of the direct map that were one leaf */
static int nsplit;

/* in what maps [from, to): these bits off; a leaf partly in it made a table first */
static void take(uint64_t from, uint64_t to, pte_t off)
{
    for (uint64_t va = from; va < to; ) {
        pte_t *t = boot_pgd, *e;
        int shift = PT_TOP_SHIFT;
        for (;;) {
            uint64_t size = 1ULL << shift;
            e = &t[va >> shift & (PT_ENTRIES - 1)];
            if (pt_there(*e) && pt_is_table(*e)) {
                t = P2V(pt_pa(*e));
                shift -= BITS;
                continue;
            }
            if (!pt_there(*e) || ((va & (size - 1)) == 0 && va + size <= to)) {
                *e &= ~off;             /* (0 stays 0) */
                va = (va & ~(size - 1)) + size;
                break;
            }
            uint64_t pa = frame_alloc();
            if (!pa)
                panic("vm: no memory for the kernel's tables");
            pte_t *n = P2V(pa);
            for (int i = 0; i < PT_ENTRIES; i++)
                n[i] = *e + ((pte_t)i << (shift - BITS - 2));
            if (t == boot_pgd && va < KERNEL_VMA) {
                if (nsplit == sizeof split / sizeof split[0])
                    panic("vm: the image in too many pieces of the direct map");
                split[nsplit].slot = (int)(e - boot_pgd);
                split[nsplit++].was = *e;
            }
            pt_order();
            *e = pt_table(pa);
        }
    }
}

/* the direct map's entry i of the top table as one writable leaf (hibernate.c:
   what puts an image back writes the code's memory too, and over any table) */
pte_t vm_top_whole(int i)
{
    for (int k = 0; k < nsplit; k++)
        if (split[k].slot == i)
            return split[k].was;
    return boot_pgd[i];
}

/* once, on the boot CPU before the others start: the code read-only, the rest
   of the image's window not run, and the direct map's alias of the code
   read-only (the direct map itself is never run: boot.S) */
static void protect_image(void)
{
    uint64_t code = (uint64_t)(uintptr_t)_start, etext = (uint64_t)(uintptr_t)_etext, data = (uint64_t)(uintptr_t)__data_start;
    uint64_t alias = (uint64_t)(uintptr_t)P2V(image_phys(_start));
    take(code, etext, E_W);
    take(etext, data, E_W | E_X);
    take(data, code + IMAGE_WINDOW, E_X);
    take(alias, alias + (data - code), E_W);
    sfence_all();
}

/* ktest=imagewx: that, as the tables have it */
static int page_is(uint64_t va, int write, int run)
{
    pte_t *t = boot_pgd, e;
    for (int shift = PT_TOP_SHIFT; ; shift -= BITS) {
        e = t[va >> shift & (PT_ENTRIES - 1)];
        if (!pt_there(e) || !pt_is_table(e))
            break;
        t = P2V(pt_pa(e));
    }
    return pt_there(e) && !!(e & E_W) == write && !!(e & E_X) == run && !(e & E_U);
}

int vm_image_wx_ok(void)
{
    uint64_t code = (uint64_t)(uintptr_t)vm_image_wx_ok, data = (uint64_t)(uintptr_t)__data_start;
    return page_is(code, 0, 1) && page_is(data - 8, 0, 0) && page_is(data, 1, 0) && page_is((uint64_t)(uintptr_t)_end - 8, 1, 0) &&
           page_is((uint64_t)(uintptr_t)P2V(image_phys(vm_image_wx_ok)), 0, 0) &&
           page_is((uint64_t)(uintptr_t)P2V(image_phys(__data_start)), 1, 0);
}

/* the tables under the kernel's half that may still grow are all made now:
   every space's copy of the half stays right */
void vm_init(void)
{
    vm_up = 1;
    if (vm_table_fill(boot_pgd, (VMALLOC_BASE >> PT_TOP_SHIFT) & (PT_ENTRIES - 1), VMALLOC_SIZE >> PT_TOP_SHIFT) < 0 ||
        vm_table_fill(boot_pgd, (IOMAP_BASE >> PT_TOP_SHIFT) & (PT_ENTRIES - 1), IOMAP_SIZE >> PT_TOP_SHIFT) < 0)
        panic("vm: no memory for the kernel's page tables");
    protect_image();
    vm_switch(vm_kernel_pml4());
}

void vm_space_new(pte_t *root)
{
    for (int i = PT_USER_SLOTS; i < PT_ENTRIES; i++)
        root[i] = boot_pgd[i];
}

void vm_space_gone(uint64_t pml4)       /* (every CPU that left it dropped its entries) */
{
    (void)pml4;
}

void vm_switch(uint64_t pml4)
{
    csr_write(satp, SATP_MODE | pml4 >> 12);
    __asm__ volatile ("sfence.vma x0, %0" : : "r"(0UL) : "memory");     /* all but the global ones */
    this_cpu->cr3 = pml4;
}

void tlb_poll(void) { }                 /* (nobody asks: the firmware does it) */

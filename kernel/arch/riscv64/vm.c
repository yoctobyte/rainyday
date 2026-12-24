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

/* the tables under the kernel's half that may still grow are all made now:
   every space's copy of the half stays right */
void vm_init(void)
{
    vm_up = 1;
    if (vm_table_fill(boot_pgd, (VMALLOC_BASE >> PT_TOP_SHIFT) & (PT_ENTRIES - 1), VMALLOC_SIZE >> PT_TOP_SHIFT) < 0 ||
        vm_table_fill(boot_pgd, (IOMAP_BASE >> PT_TOP_SHIFT) & (PT_ENTRIES - 1), IOMAP_SIZE >> PT_TOP_SHIFT) < 0)
        panic("vm: no memory for the kernel's page tables");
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

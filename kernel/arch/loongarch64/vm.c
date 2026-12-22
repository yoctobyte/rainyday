/* Rainyday loongarch64: the TLB, the address spaces, the instruction caches,
   for arch/common/vm.c. The TLB is filled by software (boot.S,
   tlb_refill) and INVTLB is the CPU's own: another CPU is asked by message
   and answers when it has done it. Only one that runs a program on the tables
   in question must do it at once; the others do it when they next take
   the big lock (bkl_taken), before which they use neither a program's
   memory nor newly mapped kernel memory.

   An entry of the TLB is a pair of pages: with one of them comes what the
   other was then, "not valid" too. So a page mapped after that faults once more
   and trap() drops the pair; for kernel memory tlb_made does.

   No address space numbers yet: each switch drops the programs' entries. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../panic.h"
#include "asm/cpu.h"
#include "asm/smp.h"
#include "loongarch.h"
#include "pt.h"

int pat_wc = 1;                         /* (MAT 2) */
extern uint64_t empty_pgd[512];         /* boot.S */

static void flush_all(void) { __asm__ volatile ("dbar 0\n\tinvtlb 0x0, $zero, $zero" : : : "memory"); }
static void flush_programs(void) { __asm__ volatile ("dbar 0\n\tinvtlb 0x3, $zero, $zero" : : : "memory"); }

void tlb_drop(uint64_t va)              /* va's pair, on this CPU */
{
    __asm__ volatile ("dbar 0\n\tinvtlb 0x6, $zero, %0" : : "r"(va & ~0xFFFUL) : "memory");
}

#define FEW 32                          /* pages: more than so many: everything */

/* what tlb_wait has to do: [lo, hi) of pml4 (0: several); kernel: of the kernel's too */
static struct { int any, kernel; uint64_t pml4, lo, hi; } owed;

/* ---- what is asked of another CPU ---- */
static struct { volatile int now, later; uint32_t maps, code, pad[12]; } cpu_tlb[MAXCPU];
static uint64_t ask_lo, ask_hi;         /* (one asks at a time: the holder of the big lock) */
static uint32_t maps_made, code_made;   /* counts: kernel mappings changed, code written */

static void drop_range(uint64_t lo, uint64_t hi)
{
    if (hi - lo > FEW * 4096)
        flush_all();
    else
        for (uint64_t va = lo; va < hi; va += 4096)
            tlb_drop(va);
}

void tlb_poll(void)
{
    int me = cpu_index();
    if (!__atomic_load_n(&cpu_tlb[me].now, __ATOMIC_ACQUIRE))
        return;
    drop_range(ask_lo, ask_hi);
    __atomic_store_n(&cpu_tlb[me].now, 0, __ATOMIC_RELEASE);
}

void bkl_taken(void)
{
    int me = cpu_index();
    if (cpu_tlb[me].later || cpu_tlb[me].maps != maps_made) {
        cpu_tlb[me].later = 0;
        cpu_tlb[me].maps = maps_made;
        flush_all();
    }
    if (cpu_tlb[me].code != code_made) {
        cpu_tlb[me].code = code_made;
        __asm__ volatile ("ibar 0" : : : "memory");
    }
}

void tlb_inval(uint64_t pml4, uint64_t va)
{
    int kernel = pml4 == vm_kernel_pml4();
    va &= ~0xFFFUL;
    if (!owed.any) {
        owed.any = 1;
        owed.kernel = kernel;
        owed.pml4 = pml4;
        owed.lo = va;
        owed.hi = va + 4096;
        return;
    }
    owed.kernel |= kernel;
    if (owed.pml4 != pml4)
        owed.pml4 = 0;
    if (va < owed.lo)
        owed.lo = va;
    if (va + 4096 > owed.hi)
        owed.hi = va + 4096;
}

void tlb_tables(uint64_t pml4, uint64_t va) { tlb_inval(pml4, va); }    /* (the TLB keeps no tables) */

void tlb_wait(void)
{
    if (!owed.any)
        return;
    owed.any = 0;
    int me = cpu_index(), asked[MAXCPU];
    drop_range(owed.lo, owed.hi);
    if (owed.kernel)
        cpu_tlb[me].maps = ++maps_made;
    if (ncpu < 2 || owed.pml4 == vm_kernel_pml4())
        return;
    ask_lo = owed.lo;
    ask_hi = owed.hi;
    for (int i = 0; i < MAXCPU; i++) {
        asked[i] = 0;
        if (i == me || !cpus[i].online || (owed.pml4 && cpus[i].cr3 != owed.pml4))
            continue;
        if (!cpus[i].cur) {             /* (idle: it takes the lock before it runs anything) */
            cpu_tlb[i].later = 1;
            continue;
        }
        asked[i] = 1;
        __atomic_store_n(&cpu_tlb[i].now, 1, __ATOMIC_SEQ_CST);
        ipi_send(i, IPI_FLUSH);
    }
    for (int i = 0; i < MAXCPU; i++)
        while (asked[i] && __atomic_load_n(&cpu_tlb[i].now, __ATOMIC_ACQUIRE) && cpus[i].online)
            cpu_relax();
}

void tlb_all(void)
{
    flush_all();
    cpu_tlb[cpu_index()].maps = ++maps_made;
    owed.any = 1;
    owed.kernel = 1;
    owed.pml4 = 0;
    owed.lo = 0;
    owed.hi = USER_TOP;
    tlb_wait();
}

void tlb_made(uint64_t pml4, uint64_t va)
{
    if (pml4 == vm_kernel_pml4()) {
        tlb_drop(va);
        cpu_tlb[cpu_index()].maps = ++maps_made;
    } else {
        __asm__ volatile ("dbar 0" : : : "memory");
    }
}

/* (the hardware keeps the instruction caches in step with stores; what a CPU
   has fetched already is dropped by IBAR, and by the ERTN to a program) */
void sync_code(uint64_t pa, uint64_t n)
{
    (void)pa; (void)n;
    __asm__ volatile ("dbar 0\n\tibar 0" : : : "memory");
    cpu_tlb[cpu_index()].code = ++code_made;
}

void vm_init(void)
{
    vm_up = 1;
    vm_switch(vm_kernel_pml4());
}

void vm_space_new(uint64_t *root) { (void)root; }       /* (the kernel's half is PGDH's) */
void vm_space_gone(uint64_t pml4) { (void)pml4; }       /* (every CPU that left it dropped its entries) */

void vm_switch(uint64_t pml4)
{
    csr_write(CSR_PGDL, pml4 == vm_kernel_pml4() ? image_phys(empty_pgd) : pml4);
    flush_programs();
    this_cpu->cr3 = pml4;
}

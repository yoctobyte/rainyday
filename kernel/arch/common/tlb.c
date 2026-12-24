/* Rainyday: the TLBs of all CPUs, for arches whose TLB instructions are the
   CPU's own: another CPU is asked by message and answers when it has done
   it. Only one that runs a program on the tables in question must do it at
   once; the others do it when they next take the big lock (bkl_taken),
   before which they use neither a program's memory nor newly mapped kernel
   memory. With CONFIG_BIGLOCK=n the scheduler takes no lock: there the
   switch to a program's tables is the place (tlb_switching, before the
   stack of the next one is used: that may lie where another's was). The
   arch has tlb_drop, tlb_here_all, code_here and tlb_made. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../spin.h"
#include "asm/cpu.h"
#include "asm/smp.h"
#include "common.h"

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
        tlb_here_all();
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
        tlb_here_all();
    }
    if (cpu_tlb[me].code != code_made) {
        cpu_tlb[me].code = code_made;
        code_here();
    }
}

/* vm_switch, once this CPU's cr3 says pml4 and before it drops what the TLB
   has of programs: a CPU that changed those tables either sees that cr3, and
   asks, or its change is seen by the walks after this */
void tlb_switching(void)
{
    if (!FINE_LOCKS)
        return;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    bkl_taken();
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

void tlb_tables(uint64_t pml4, uint64_t va)     /* (the TLB keeps no tables) */
{
    tlb_inval(pml4, va);
#ifdef ARCH_TLB_STALE_PAIRS
    tlb_inval(pml4, va & ~0x1FFFFFUL);
    tlb_inval(pml4, va | 0x1FF000);
#endif
}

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
    __atomic_thread_fence(__ATOMIC_SEQ_CST);     /* (the tables before their users: tlb_switching) */
    ask_lo = owed.lo;
    ask_hi = owed.hi;
    for (int i = 0; i < MAXCPU; i++) {
        asked[i] = 0;
        if (i == me || !cpus[i].online || (owed.pml4 && cpus[i].cr3 != owed.pml4))
            continue;
        if (!FINE_LOCKS && !cpus[i].cur) {             /* (idle: it takes the lock before it runs anything) */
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
    tlb_here_all();
    cpu_tlb[cpu_index()].maps = ++maps_made;
    owed.any = 1;
    owed.kernel = 1;
    owed.pml4 = 0;
    owed.lo = 0;
    owed.hi = USER_TOP;
    tlb_wait();
}

void tlb_maps_changed(void)
{
    cpu_tlb[cpu_index()].maps = ++maps_made;
}

void tlb_code_changed(void)
{
    cpu_tlb[cpu_index()].code = ++code_made;
}

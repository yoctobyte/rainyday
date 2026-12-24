/* Rainyday arm: the direct map, the TLB, the address spaces' numbers, the
   instruction caches, for arch/common/vm.c. As aarch64's. A TLBI by address goes to every address
   space and every CPU at once ("is"), so there is nothing to ask of the
   other CPUs. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../kprintf.h"
#include "asm/smp.h"
#include "arm.h"
#include "pt.h"

extern uint64_t empty_pgd[512];         /* boot.S */

int pat_wc = 1;                         /* (write-combining: normal non-cacheable) */

void tlb_inval(uint64_t pml4, uint64_t va)
{
    (void)pml4;
    dsb_ishst();
    write_cp((uint32_t)va & ~0xFFFu, 0, c8, c3, 3);     /* TLBIMVAAIS */
}

void tlb_tables(uint64_t pml4, uint64_t va)      /* (the same: it takes the walks too) */
{
    tlb_inval(pml4, va);
}

void tlb_wait(void)
{
    dsb_ish();
    isb();
}

void tlb_all(void)
{
    dsb_ishst();
    write_cp(0, 0, c8, c3, 0);          /* TLBIALLIS */
    dsb_ish();
    isb();
}

/* (an entry that was not valid is in no TLB: only the store must be seen) */
void tlb_made(uint64_t pml4, uint64_t va)
{
    (void)pml4; (void)va;
    dsb_ishst();
    isb();
}

/* bytes at pa about to be run as code: out of the data cache to where
   instruction fetches look, and the instruction caches and branch
   predictors told */
void sync_code(uint64_t pa, uint64_t n)
{
    uint32_t line = 4u << (read_cp(0, c0, c0, 1) >> 16 & 0xF);          /* CTR.DminLine */
    uint32_t a = (uint32_t)(unsigned long)P2V(pa) & ~(line - 1), end = (uint32_t)(unsigned long)P2V(pa + n);
    for (; a < end; a += line)
        write_cp(a, 0, c7, c11, 1);     /* DCCMVAU */
    dsb_ish();
    write_cp(0, 0, c7, c1, 0);          /* ICIALLUIS */
    write_cp(0, 0, c7, c1, 6);          /* BPIALLIS */
    dsb_ish();
    isb();
}

/* RAM into the direct map, in 2 MiB pieces (a partly covered one too: the
   ends of RAM), over what boot.S put there; what is out of its reach is no
   RAM to anyone after this */
void vm_map_ram(void)
{
    const uint64_t MB2 = 2ULL << 20, top = RAM_BASE + DIRECT_MAP_SIZE;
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
        for (uint64_t a = lo & ~(MB2 - 1); a < hi; a += MB2)
            boot_pmds[(a - RAM_BASE) >> 21] = pt_leaf(a, PTE_W | PTE_NX | PTE_PS, 0);
    }
    boot.nmmap = k;
    tlb_all();
    if (lost)
        kprintf("rainyday: %llu MiB of RAM out of a 32-bit kernel's reach, not used\n", (unsigned long long)lost >> 20);
}

uint64_t arch_direct_map(uint64_t top) { return top; }  /* (vm_map_ram did it) */

void vm_init(void)
{
    vm_up = 1;
    vm_leave_idmap();
}

/* ASIDs: a TLB entry of a program's carries its space's number, so a switch
   drops nothing. 1..255 (every CPU has 8 bits), each given to a space when
   it first runs and kept until the space goes or another needs the number;
   0 is the empty table's. A space has the same number on every CPU. */
#define NASID 256
static uint64_t asid_owner[NASID];      /* its tables; 0: free, and nothing of it in any TLB */

static void asid_flush(int a)
{
    dsb_ishst();
    write_cp((uint32_t)a, 0, c8, c3, 2);        /* TLBIASIDIS */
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
    if (!none && this_cpu->cr3 != pml4)
        predictor_flush();              /* (0163: Spectre v2) */
    write_cp64(none ? image_phys(empty_pgd) : pml4 | (uint64_t)asid_get(pml4) << 48, 0, c2);       /* TTBR0 */
    isb();
    this_cpu->cr3 = pml4;
}

/* this CPU off boot.S's identity map, whose entries belong to no ASID */
void vm_leave_idmap(void)
{
    vm_switch(vm_kernel_pml4());
    __asm__ volatile ("dsb nshst\n\tmcr p15, 0, %0, c8, c7, 0\n\tdsb nsh\n\tisb" : : "r"(0) : "memory");  /* TLBIALL */
}

void vm_space_new(uint64_t *root)
{
    (void)root;
}

void vm_space_gone(uint64_t pml4)
{
    for (int a = 1; a < NASID; a++)
        if (asid_owner[a] == pml4) {
            asid_flush(a);
            asid_owner[a] = 0;
        }
}

void bkl_taken(void) { }                /* (TLBI and IC reach every CPU by themselves) */

void tlb_poll(void) { }                 /* (nobody asks: TLBI reaches every CPU) */

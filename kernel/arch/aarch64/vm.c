/* Rainyday aarch64: the TLB, the address spaces' numbers, the instruction
   caches, for arch/common/vm.c. A TLBI by address goes to every address
   space and every CPU at once ("is"), so there is nothing to ask of the
   other CPUs. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "asm/smp.h"
#include "arm64.h"
#include "pt.h"

extern uint64_t empty_pgd[512];         /* boot.S */

int pat_wc = 1;                         /* (write-combining: normal non-cacheable) */

void tlb_inval(uint64_t pml4, uint64_t va)
{
    (void)pml4;
    dsb_ishst();
    __asm__ volatile ("tlbi vaae1is, %0" : : "r"((va >> 12) & 0xFFFFFFFFFFFUL) : "memory");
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
    __asm__ volatile ("tlbi vmalle1is" : : : "memory");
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
   instruction fetches look, and the instruction caches told, unless the
   CPU says it needs neither (CTR_EL0's IDC, DIC) */
void sync_code(uint64_t pa, uint64_t n)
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

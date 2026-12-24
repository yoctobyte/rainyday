/* Rainyday aarch64: the TLB, the address spaces' numbers, the instruction
   caches, for arch/common/vm.c. A TLBI by address goes to every address
   space and every CPU at once ("is"), so there is nothing to ask of the
   other CPUs. */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "asm/smp.h"
#include "../../panic.h"
#include "../../kprintf.h"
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

/* ---- the kernel's own tables: W^X, and KPTI ---- */

int kpti_on;
uint64_t pt_kernel_ng;
extern uint64_t kpti_pgd[512];          /* boot.S: right after boot_pgd */
extern char _start[], _etext[], __data_start[], _end[], kpti_vectors[], ttbr1_load[];
static uint64_t kpti_pud[512] __attribute__((aligned(4096))), kpti_pmd[512] __attribute__((aligned(4096))),
                kpti_pte[512] __attribute__((aligned(4096)));

static uint64_t new_table(void)
{
    uint64_t t = frame_alloc();
    if (!t)
        panic("vm: no memory for the kernel's tables");
    return t;
}

/* the kernel's tables copied (free: such a copy given back) */
static uint64_t copy_tables(const uint64_t *t, int shift)
{
    uint64_t pa = new_table(), *to = P2V(pa);
    for (int i = 0; i < 512; i++)
        to[i] = shift > 12 && pt_is_table(t[i]) ? pt_table(copy_tables(P2V(D_ADDR(t[i])), shift - 9)) : t[i];
    return pa;
}

static void free_copy(uint64_t pa, int shift)
{
    const uint64_t *t = P2V(pa);
    for (int i = 0; i < 512 && shift > 12; i++)
        if (pt_is_table(t[i]))
            free_copy(D_ADDR(t[i]), shift - 9);
    frame_free(pa);
}

/* in what maps [lo, hi]: set and clear these bits; a block partly in it is
   made a table first. (No CPU is on these tables meanwhile.) */
static void change(uint64_t *t, int shift, uint64_t base, uint64_t lo, uint64_t hi, uint64_t set, uint64_t clear)
{
    for (int i = 0; i < 512; i++) {
        uint64_t va = base + ((uint64_t)i << shift), last = va + ((1UL << shift) - 1);
        if (!pt_there(t[i]) || last < lo || va > hi)
            continue;
        if (shift > 12 && !pt_is_table(t[i])) {
            if (va < lo || last > hi) {
                uint64_t pa = new_table(), *n = P2V(pa);
                for (int k = 0; k < 512; k++)
                    n[k] = (t[i] + ((uint64_t)k << (shift - 9))) | (shift == 21 ? D_TABLE : 0);
                t[i] = pt_table(pa);
            }
        }
        if (shift > 12 && pt_is_table(t[i]))
            change(P2V(D_ADDR(t[i])), shift - 9, va, lo, hi, set, clear);
        else
            t[i] = (t[i] & ~clear) | set;
    }
}

#define KERNEL_BASE 0xFFFF000000000000UL        /* what TTBR1 maps */

static void set_kernel(const char *from, const char *to, uint64_t set, uint64_t clear)
{
    change(boot_pgd, 39, KERNEL_BASE, (uint64_t)from, (uint64_t)to - 1, set, clear);
}

/* once, on the boot CPU before the others start: the image's code read-only,
   the rest of its window not for running, the direct map's alias of the code
   read-only (0194); and with KPTI every entry of the kernel's not global */
static void kernel_tables(void)
{
    void (*load)(uint64_t) = (void (*)(uint64_t))image_phys(ttbr1_load);
    char *alias = P2V(image_phys(_start));
    uint64_t copy = copy_tables(boot_pgd, 39);
    dsb_sy();
    load(copy);
    set_kernel(_start, _etext, D_RO, 0);
    set_kernel(_etext, __data_start, D_RO | D_PXN, 0);
    set_kernel(__data_start, (char *)KERNEL_VMA + (64UL << 20), D_PXN, 0);
    set_kernel(alias, alias + (__data_start - _start), D_RO, 0);
    if (cpu_pti_wanted()) {
        kpti_on = 1;
        pt_kernel_ng = D_NG;
        change(boot_pgd, 39, KERNEL_BASE, KERNEL_BASE, ~0UL, D_NG, 0);
        uint64_t va = (uint64_t)kpti_vectors;
        kpti_pgd[va >> 39 & 511] = pt_table(image_phys(kpti_pud));
        kpti_pud[va >> 30 & 511] = pt_table(image_phys(kpti_pmd));
        kpti_pmd[va >> 21 & 511] = pt_table(image_phys(kpti_pte));
        kpti_pte[va >> 12 & 511] = pt_leaf(image_phys(kpti_vectors), 0, 0);
        kprintf("rainyday: KPTI on (pti=on): user mode runs on tables with only the entry page of the kernel\n");
    }
    dsb_sy();
    load(image_phys(boot_pgd));
    free_copy(copy, 39);
}

/* ktest=imagewx: that, as the tables have it */
static int page_is(uint64_t va, int write, int run)
{
    uint64_t *t = boot_pgd, e = 0;
    for (int shift = 39; shift >= 12; shift -= 9) {
        e = t[va >> shift & 511];
        if (shift == 12 || !pt_is_table(e))
            break;
        t = P2V(D_ADDR(e));
    }
    return pt_there(e) && !(e & D_RO) == !!write && !(e & D_PXN) == !!run && (e & D_UXN) && (e & D_NG) == pt_kernel_ng;
}

int vm_image_wx_ok(void)
{
    uint64_t code = (uint64_t)vm_image_wx_ok, data = (uint64_t)__data_start, bss = (uint64_t)_end - 8;
    uint64_t alias = (uint64_t)P2V(image_phys((void *)code));
    return page_is(code, 0, 1) && page_is(data - 8, 0, 0) && page_is(data, 1, 0) && page_is(bss, 1, 0) &&
           page_is(alias, 0, 0) && page_is((uint64_t)P2V(image_phys((void *)data)), 1, 0);
}

void vm_init(void)
{
    vm_up = 1;
    kernel_tables();
    vm_leave_idmap();
}

/* ASIDs: a TLB entry of a program's carries its space's number, so a switch
   drops nothing. 1..255 (every CPU has 8 bits), each given to a space when
   it first runs and kept until the space goes or another needs the number;
   0 is the empty table's. A space has the same number on every CPU. With
   KPTI two of them: twice the number for the kernel's side, the next one
   the program's (entry.S), so there are half as many. */
#define NASID_MAX 256
#define NASID (kpti_on ? NASID_MAX / 2 : NASID_MAX)
static uint64_t asid_owner[NASID_MAX];      /* its tables; 0: free, and nothing of it in any TLB */

static void asid_flush(int a)
{
    dsb_ishst();
    if (kpti_on) {
        a *= 2;
        __asm__ volatile ("tlbi aside1is, %0" : : "r"((uint64_t)(a + 1) << 48) : "memory");
    }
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
    return (int)((pml4 >> 12) % (unsigned)(NASID - 1));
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
    if (!none && (cpu_flaws & FLAW_V2_CALL) && this_cpu->cr3 != pml4)
        psci(SMCCC_WORKAROUND_1, 0, 0, 0);
    if (kpti_on) {                      /* (the ASID is TTBR1's: no program's tables while it changes) */
        write_sysreg(image_phys(empty_pgd), ttbr0_el1);
        isb();
        write_sysreg(image_phys(boot_pgd) | (none ? 0 : (uint64_t)asid_get(pml4) * 2) << 48, ttbr1_el1);
        isb();
        if (!none)
            write_sysreg(pml4, ttbr0_el1);
    } else
        write_sysreg(none ? image_phys(empty_pgd) : pml4 | (uint64_t)asid_get(pml4) << 48, ttbr0_el1);
    isb();
    this_cpu->cr3 = pml4;
}

/* this CPU off boot.S's identity map, whose entries belong to no ASID */
void vm_leave_idmap(void)
{
    if (kpti_on) {
        write_sysreg(read_sysreg(tcr_el1) | 1UL << 22, tcr_el1);        /* A1: the ASID is TTBR1's */
        write_sysreg((uint64_t)kpti_vectors, vbar_el1);
        isb();
    }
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

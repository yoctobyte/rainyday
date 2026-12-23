/* Rainyday i686: the direct map, the TLB and the top tables, for
   arch/common/vm.c. INVLPG is the CPU's own: the others are asked by message
   (arch/x86_64/smp.c's tlb_shoot). */
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../multiboot.h"
#include "../../panic.h"
#include "../../kprintf.h"
#include "../common/common.h"
#include "../x86_64/x86.h"
#include "asm/smp.h"
#include "pt.h"

extern uint64_t boot_pds[4][512];       /* boot.S: the level-2 tables of the kernel's half, 2 and 3 */

static int owed;                        /* tlb_wait has to ask the others */
static uint64_t owed_pml4;

void tlb_inval(uint64_t pml4, uint64_t va)
{
    __asm__ volatile ("invlpg (%0)" : : "r"((uint32_t)va) : "memory");
    owed_pml4 = !owed || owed_pml4 == pml4 ? pml4 : vm_kernel_pml4();   /* (the kernel's: everyone) */
    owed = 1;
}

void tlb_tables(uint64_t pml4, uint64_t va) { tlb_inval(pml4, va); }    /* (INVLPG drops what the CPU keeps of the tables too) */

void tlb_wait(void)
{
    if (owed) {
        owed = 0;
        tlb_shoot(owed_pml4);
    }
}

void tlb_all(void)
{
    write_cr3(read_cr3());
    tlb_shoot(vm_kernel_pml4());
}

void tlb_made(uint64_t pml4, uint64_t va) { (void)pml4; (void)va; }     /* (what was not there is in no TLB) */
void tlb_poll(void) { }
void bkl_taken(void) { }
void kpti_user_flush(void) { }          /* (no KPTI here) */
void sync_code(uint64_t pa, uint64_t n) { (void)pa; (void)n; }          /* (instruction fetches see every store) */
void vm_space_new(uint64_t *root) { (void)root; }                       /* (pt_root_alloc did it) */
void vm_space_gone(uint64_t pml4) { (void)pml4; }

/* boot.S mapped all the window; RAM past it is out of reach */
uint64_t arch_direct_map(uint64_t top)
{
    uint64_t lost = 0;
    for (int i = 0; i < boot.nmmap; i++) {
        uint64_t lo = boot.mmap[i].addr, hi = lo + boot.mmap[i].len;
        if (boot.mmap[i].type == 1 && hi > DIRECT_MAP_SIZE)
            lost += hi - (lo > DIRECT_MAP_SIZE ? lo : DIRECT_MAP_SIZE);
    }
    if (lost)
        kprintf("rainyday: %llu MiB of RAM out of a 32-bit kernel's reach, not used\n", (unsigned long long)lost >> 20);
    for (int i = 0; i < boot.nmods; i++)
        if (boot.mods[i].end > DIRECT_MAP_SIZE)
            panic("the loader put the initramfs past the first 1.5 GiB, out of a 32-bit kernel's reach");
    (void)top;
    return DIRECT_MAP_SIZE;
}

/* EFER.NXE: the no-execute bit, where the CPU has it (else a set bit 63
   would be a reserved one: pt_leaf leaves it out) */
void vm_detect_nx(void)
{
    uint32_t r[4];
    cpuid(0x80000000, 0, r);
    nx_supported = 0;
    if (r[0] >= 0x80000001 && r[0] < 0x90000000) {
        cpuid(0x80000001, 0, r);
        nx_supported = (r[3] >> 20) & 1;
    }
    if (nx_supported)
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1 << 11);
}

void vm_init(void)
{
    vm_up = 1;
    boot_pgd[0] = 0;                    /* boot.S's identity map */
    write_cr3(vm_kernel_pml4());
}

void vm_switch(uint64_t pml4)
{
    if (this_cpu->cr3 != pml4) {
        this_cpu->cr3 = pml4;
        write_cr3(pml4);
    }
}

/* a program's top table: its two level-2 tables, the kernel's two. (An
   entry of this level has no other bit than "present".) */
uint64_t pt_root_alloc(void)
{
    uint64_t root = frame_alloc(), a = root ? frame_alloc() : 0, b = a ? frame_alloc() : 0;
    if (!b) {
        if (a)
            frame_free(a);
        if (root)
            frame_free(root);
        return 0;
    }
    uint64_t *t = P2V(root);
    t[0] = a | PTE_P;
    t[1] = b | PTE_P;
    t[2] = boot_pgd[2];
    t[3] = boot_pgd[3];
    page_tables += 3;
    return root;
}

void pt_root_free(uint64_t root)        /* (its level-2 tables are gone already) */
{
    frame_free(root);
    page_tables--;
}

/* for the page other CPUs start in: physical addresses at the same virtual
   ones, by the direct map's own table */
uint64_t vm_tramp_tables(void)
{
    uint64_t root = frame_alloc();
    if (root) {
        uint64_t *t = P2V(root);
        t[0] = t[2] = boot_pgd[2];
        t[3] = boot_pgd[3];
    }
    return root;
}

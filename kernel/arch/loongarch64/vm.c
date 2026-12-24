/* Rainyday loongarch64: the TLB, the address spaces, the instruction caches,
   for arch/common/vm.c and tlb.c. The TLB is filled by software (boot.S,
   tlb_refill) and INVTLB is the CPU's own.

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

void tlb_here_all(void) { __asm__ volatile ("dbar 0\n\tinvtlb 0x0, $zero, $zero" : : : "memory"); }
static void flush_programs(void) { __asm__ volatile ("dbar 0\n\tinvtlb 0x3, $zero, $zero" : : : "memory"); }

void tlb_drop(uint64_t va)              /* va's pair, on this CPU */
{
    __asm__ volatile ("dbar 0\n\tinvtlb 0x6, $zero, %0" : : "r"(va & ~0xFFFUL) : "memory");
}

void code_here(void) { __asm__ volatile ("ibar 0" : : : "memory"); }

void tlb_made(uint64_t pml4, uint64_t va)
{
    if (pml4 == vm_kernel_pml4()) {
        tlb_drop(va);
        tlb_maps_changed();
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
    tlb_code_changed();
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
    this_cpu->cr3 = pml4;
    tlb_switching();
    csr_write(CSR_PGDL, pml4 == vm_kernel_pml4() ? image_phys(empty_pgd) : pml4);
    flush_programs();
}

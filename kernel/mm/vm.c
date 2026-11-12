/* Gibux: 4-level page tables. Kernel half shared, user half per process. */
#include "../mm.h"
#include "../lib/string.h"
#include "../arch/x86_64/x86.h"

extern uint64_t boot_pml4[512];         /* boot.S, in the kernel image */

#define KERNEL_IMAGE_TO_PHYS(va) ((uint64_t)(va) - KERNEL_VMA)

uint64_t vm_kernel_pml4(void)
{
    return KERNEL_IMAGE_TO_PHYS(boot_pml4);
}

void vm_init(void)
{
    boot_pml4[0] = 0;                   /* the identity map was for boot.S only */
    write_cr3(vm_kernel_pml4());
}

void vm_switch(uint64_t pml4)
{
    write_cr3(pml4);
}

uint64_t vm_create(void)
{
    uint64_t pml4 = frame_alloc();
    if (!pml4)
        return 0;
    uint64_t *dst = P2V(pml4);
    for (int i = 256; i < 512; i++)
        dst[i] = boot_pml4[i];
    return pml4;
}

/* The entry for va at the last level, creating tables on the way if asked. */
static uint64_t *walk(uint64_t pml4, uint64_t va, int create)
{
    uint64_t *table = P2V(pml4);
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t *e = &table[(va >> shift) & 511];
        if (!(*e & PTE_P)) {
            if (!create)
                return 0;
            uint64_t t = frame_alloc();
            if (!t)
                return 0;
            /* intermediate levels allow everything; the leaf decides */
            *e = t | PTE_P | PTE_W | PTE_U;
        }
        table = P2V(PTE_ADDR(*e));
    }
    return &table[(va >> 12) & 511];
}

int vm_map(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    uint64_t *e = walk(pml4, va, 1);
    if (!e)
        return -1;
    *e = pa | flags | PTE_P;
    return 0;
}

uint64_t vm_lookup(uint64_t pml4, uint64_t va)
{
    uint64_t *e = walk(pml4, va, 0);
    if (!e || !(*e & PTE_P))
        return 0;
    return PTE_ADDR(*e);
}

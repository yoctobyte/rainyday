/* Rainyday x86-64: what of a sleep (suspend.c, shared with i686) is this
   CPU's: the registers with its page tables and segments, and the tables of a
   hibernation's last step. */
#include <stdint.h>
#include "x86.h"
#include "asm/hib.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"

#define MSR_FS_BASE 0xC0000100
#define MSR_GS_BASE 0xC0000101
#define MSR_KERNEL_GS_BASE 0xC0000102

void sleep_regs_keep(struct sleep_regs *r)
{
    r->cr3 = read_cr3();
    r->fs = rdmsr(MSR_FS_BASE);
    r->gs = rdmsr(MSR_GS_BASE);
    r->kgs = rdmsr(MSR_KERNEL_GS_BASE);
}

void sleep_regs_set(const struct sleep_regs *r)
{
    write_cr3(r->cr3);
    wrmsr(MSR_FS_BASE, r->fs);
    wrmsr(MSR_GS_BASE, r->gs);
    wrmsr(MSR_KERNEL_GS_BASE, r->kgs);
}

/* hibernation's resume (suspend.c): the direct map's page holding pa runs
   code, for the one jump into the stub copied there. Since 0194 the direct
   map runs nothing; the stub's first instruction leaves this map for the
   resume's own tables, and nothing comes back to it. */
void vm_direct_exec(uint64_t pa)
{
    uint64_t va = (uint64_t)P2V(pa);
    uint64_t *t = P2V(PTE_ADDR(read_cr3()));
    for (int shift = 39;; shift -= 9) {
        uint64_t *e = &t[(va >> shift) & 511];
        *e &= ~PTE_NX;
        if (shift == 12 || (*e & PTE_PS))
            break;
        t = P2V(PTE_ADDR(*e));
    }
    __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
}

/* 2 MiB pages over the RAM (the first 4 GiB at least: the devices' holes are
   harmless; one table of 1 GiB directories, so to 512 GiB), at 0, in the direct map, and
   the kernel's mapping (its first GiB) */
uint64_t hib_tables(void)
{
    uint64_t pml4 = frame_alloc(), pdpt = frame_alloc(), kpdpt = frame_alloc();
    if (!pml4 || !pdpt || !kpdpt)
        return 0;
    uint64_t gibs = (hib_ram_top() + (1ull << 30) - 1) >> 30, pd0 = 0;
    if (gibs < 4)
        gibs = 4;
    for (uint64_t i = 0; i < gibs && i < 512; i++) {
        uint64_t pd = frame_alloc();
        if (!pd)
            return 0;
        uint64_t *t = P2V(pd);
        for (int k = 0; k < 512; k++)
            t[k] = ((i << 30) + ((uint64_t)k << 21)) | 0x83;   /* present, writable, 2 MiB */
        ((uint64_t *)P2V(pdpt))[i] = pd | 3;
        if (i == 0)
            pd0 = pd;
    }
    ((uint64_t *)P2V(kpdpt))[510] = pd0 | 3;
    ((uint64_t *)P2V(pml4))[0] = pdpt | 3;
    ((uint64_t *)P2V(pml4))[256] = pdpt | 3;   /* (DIRECT_MAP: slot 256) */
    ((uint64_t *)P2V(pml4))[511] = kpdpt | 3;  /* (KERNEL_VMA: slot 511, then 510) */
    return pml4;
}

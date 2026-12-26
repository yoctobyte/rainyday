/* Rainyday i686: what of a sleep (arch/x86_64/suspend.c) is this CPU's: its
   page tables, and those of a hibernation's last step. */
#include <stdint.h>
#include "../x86_64/x86.h"
#include "asm/hib.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "pt.h"

extern uint64_t boot_pds[4][512];       /* boot.S, vm.c */

void sleep_regs_keep(struct sleep_regs *r) { r->cr3 = (uint32_t)read_cr3(); }
void sleep_regs_set(const struct sleep_regs *r) { write_cr3(r->cr3); }

/* (the stub leaves these tables with its first instructions) */
void vm_direct_exec(uint64_t pa)
{
    uint64_t *e = &boot_pds[2][pa >> 21];       /* (the direct map: on into the next table) */
    if (pt_is_table(*e))
        e = &((uint64_t *)P2V(PTE_ADDR(*e)))[pa >> 12 & 511];
    *e &= ~PTE_NX;
    write_cr3(read_cr3());
}

/* 2 MiB pages: the direct map and the kernel's, where they always are */
uint64_t hib_tables(void)
{
    uint64_t root = frame_alloc(), pd[2] = { frame_alloc(), frame_alloc() };
    if (!root || !pd[0] || !pd[1])
        return 0;
    for (int i = 0; i < 512; i++)
        ((uint64_t *)P2V(root))[i] = ((uint64_t *)P2V(pd[0]))[i] = ((uint64_t *)P2V(pd[1]))[i] = 0;
    for (int k = 0; k < 2; k++)
        ((uint64_t *)P2V(root))[2 + k] = pd[k] | PTE_P;
    for (uint32_t i = 0; i < DIRECT_MAP_SIZE >> 21; i++)
        ((uint64_t *)P2V(pd[i / 512]))[i % 512] = (uint64_t)i << 21 | PTE_P | PTE_W | PTE_PS;
    for (uint32_t i = 0; i < IMAGE_MAX >> 21; i++)
        ((uint64_t *)P2V(pd[1]))[(KERNEL_VMA >> 21 & 511) + i] = (uint64_t)i << 21 | PTE_P | PTE_W | PTE_PS;
    return root;
}

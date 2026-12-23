/* Rainyday i686: page table entries (PAE: x86-64's, three levels), for
   arch/common/vm.c. mm/vm.h's flags are these bits already. The top table has
   4 entries (in a page of its own), which the CPU reads only when CR3 is
   written: so its level-2 tables are all there from the start (vm.c), the
   kernel's two shared by everybody. */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm/vm.h"

extern uint64_t boot_pgd[512];          /* boot.S */
#define pt_kernel boot_pgd
#define PT_TOP_SHIFT  30
#define PT_USER_SLOTS 2                 /* of a program's top table */
#define PT_KERNEL_LOW KERNEL_LOW
#define PT_DIRECT_OWN                   /* vm.c: arch_direct_map (boot.S mapped it all) */
#define PT_OWN_ROOT                     /* vm.c: */
uint64_t pt_root_alloc(void);
void pt_root_free(uint64_t root);

static inline uint64_t pt_leaf(uint64_t pa, uint64_t flags, int user)
{
    (void)user;
    return pa | PTE_P | (flags & ((nx_supported ? PTE_NX : 0) | PTE_W | PTE_U | PTE_PWT | PTE_PCD | PTE_PS));
}
static inline uint64_t pt_flags(uint64_t e, int user) { (void)user; return e & PTE_P ? e & ~0x60ULL : 0; }   /* (less accessed, dirty) */
static inline uint64_t pt_table(uint64_t pa) { return pa | PTE_P | PTE_W | PTE_U; }
static inline uint64_t pt_pa(uint64_t e) { return PTE_ADDR(e); }
static inline int pt_there(uint64_t e) { return (e & PTE_P) != 0; }
static inline int pt_is_table(uint64_t e) { return (e & (PTE_P | PTE_PS)) == PTE_P; }  /* (not at the last level) */
static inline int pt_is_block(uint64_t e) { return (e & (PTE_P | PTE_PS)) == (PTE_P | PTE_PS); }
static inline uint64_t pt_of_block(uint64_t e, int i) { return (e & ~PTE_PS) + (uint64_t)i * 4096; }    /* its i-th page */
static inline void pt_order(void) { __asm__ volatile ("" : : : "memory"); }

#endif

/* Rainyday loongarch64: page table entries, for arch/common/vm.c: 4 levels; a
   program's tables are its own (PGDL), the kernel's (PGDH, boot_pgd) one set
   for all, without the direct map, which is a window of the CPU's. An entry
   for a table is its address alone; the TLB's refill (boot.S) takes entries
   as they are, a table that is not there as pages that are not valid. */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm/vm.h"

extern uint64_t boot_pgd[512];          /* boot.S */
#define pt_kernel boot_pgd
#define pt_direct boot_pgd              /* (not used:) */
#define PT_DIRECT_FIXED 1
#define PT_TOP_SHIFT  39
#define PT_USER_SLOTS 256               /* of a program's top table */

#define E_V     (1UL << 0)
#define E_D     (1UL << 1)              /* may be written */
#define E_USER  (3UL << 2)              /* PLV 3 */
#define E_MAT(n) ((uint64_t)(n) << 4)   /* 0 device, 1 cached, 2 write-combining */
#define E_G     (1UL << 6)              /* a page's; in a 2 MiB entry the bit says that it is one */
#define E_HUGE  (1UL << 6)
#define E_P     (1UL << 7)              /* software's: there is a page (not valid: PROT_NONE, which the
                                           kernel's copies must fault on too) */
#define E_HG    (1UL << 12)             /* a 2 MiB entry's G */
#define E_NX    (1UL << 62)

static inline uint64_t pt_leaf(uint64_t pa, uint64_t f, int user)
{
    uint64_t e = pa | E_P | E_MAT(f & PTE_PCD ? 0 : f & PTE_PWT ? 2 : 1);
    if (f & PTE_W)
        e |= E_D;
    if (f & PTE_NX)
        e |= E_NX;
    if (user)
        e |= f & PTE_U ? E_V | E_USER : 0;
    else
        e |= E_V | (f & PTE_PS ? E_HG : E_G);
    return e | (f & PTE_PS ? E_HUGE : 0);
}

static inline uint64_t pt_pa(uint64_t e) { return e & 0x0000FFFFFFFFF000UL; }  /* (a program's: no E_HG) */
static inline uint64_t pt_table(uint64_t pa) { return pa; }
#define E_SOFT  (1UL << 9)              /* swap (vm.c): not valid, no page: a swap entry's number */
static inline int pt_there(uint64_t e) { return e && !(e & E_SOFT); }
static inline int pt_is_table(uint64_t e) { return e && !(e & E_P); }
static inline int pt_is_block(uint64_t e) { return (e & (E_P | E_HUGE)) == (E_P | E_HUGE); }   /* (not at the last level) */

static inline uint64_t pt_flags(uint64_t e, int user)
{
    if (!(e & E_P))
        return 0;
    return pt_pa(e) | PTE_P | (e & E_D ? PTE_W : 0) | ((e & E_USER) ? PTE_U : 0) | (e & E_NX ? PTE_NX : 0) |
           (user && (e & E_HUGE) ? PTE_PS : 0) |
           ((e & E_MAT(3)) == E_MAT(0) ? PTE_PCD | PTE_PWT : (e & E_MAT(3)) == E_MAT(2) ? PTE_PWT : 0);
}

static inline uint64_t pt_of_block(uint64_t e, int i) { return (e & ~E_HUGE) + (uint64_t)i * 4096; }   /* its i-th page */
static inline void pt_order(void) { __asm__ volatile ("dbar 0" : : : "memory"); }

static inline uint64_t pt_soft(uint64_t val) { return val >> 40 ? 0 : val << 12 | E_SOFT; }
static inline uint64_t pt_soft_val(uint64_t e) { return e & E_SOFT ? e >> 12 : 0; }
/* (no accessed bit: a page asked about is not valid, but the rest says still whose it is) */
static inline int pt_young(uint64_t *e)
{
    if (!(*e & E_V))                    /* (asked before, or PROT_NONE) */
        return 0;
    *(volatile uint64_t *)e &= ~E_V;
    return 1;
}
static inline int pt_used(uint64_t *e)
{
    if ((*e & E_V) || !(*e & E_USER))
        return 0;
    *(volatile uint64_t *)e |= E_V;
    return 1;
}

#endif

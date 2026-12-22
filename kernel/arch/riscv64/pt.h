/* Rainyday riscv64: page table entries, for arch/common/vm.c: Sv39, 3 levels.
   A program's top table has the kernel's half too, the same in all
   (vm_space_new). */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm/vm.h"

extern uint64_t boot_pgd[512];          /* boot.S */
#define pt_kernel boot_pgd
#define pt_direct (&boot_pgd[256])      /* the entries of the direct map's GiBs */
#define PT_TOP_SHIFT  30
#define PT_USER_SLOTS 256               /* of a program's top table */

#define E_V   (1UL << 0)
#define E_R   (1UL << 1)
#define E_W   (1UL << 2)
#define E_X   (1UL << 3)
#define E_U   (1UL << 4)
#define E_G   (1UL << 5)
#define E_A   (1UL << 6)                /* always set, as D: a CPU may fault where they are clear */
#define E_D   (1UL << 7)
#define E_WC  (1UL << 8)                /* (software's: PTE_PWT, PTE_PCD) */
#define E_DEV (1UL << 9)
#define E_PBMT_NC (1UL << 61)
#define E_PBMT_IO (2UL << 61)
/* A program's page that it may not touch (PROT_NONE): not valid, so that the
   kernel's copies with SUM fault on it as well; G, which no other entry of a
   program's has, says that there is a page */
#define E_KEPT E_G

extern int has_pbmt;                    /* memory types in the entry (Svpbmt); without: the platform's own */

static inline uint64_t pt_leaf(uint64_t pa, uint64_t f, int user)
{
    uint64_t e = pa >> 12 << 10 | E_R | E_A | E_D;
    if (f & PTE_W)
        e |= E_W;
    if (!(f & PTE_NX))
        e |= E_X;
    if (f & PTE_PCD)
        e |= E_DEV | (has_pbmt ? E_PBMT_IO : 0);
    else if (f & PTE_PWT)
        e |= E_WC | (has_pbmt ? E_PBMT_NC : 0);
    if (!user)
        return e | E_V | E_G;
    return e | (f & PTE_U ? E_V | E_U : E_KEPT);
}

static inline uint64_t pt_pa(uint64_t e) { return (e >> 10 & 0xFFFFFFFFFFFUL) << 12; }
static inline uint64_t pt_table(uint64_t pa) { return pa >> 12 << 10 | E_V; }
static inline int pt_there(uint64_t e) { return e != 0; }
static inline int pt_is_table(uint64_t e) { return (e & (E_V | E_R | E_W | E_X)) == E_V; }
static inline int pt_is_block(uint64_t e) { return (e & E_R) != 0; }    /* (every leaf has R) */

static inline uint64_t pt_flags(uint64_t e, int user)
{
    (void)user;
    if (!e)
        return 0;
    return pt_pa(e) | PTE_P | (e & E_W ? PTE_W : 0) | (e & E_U ? PTE_U : 0) | (e & E_X ? 0 : PTE_NX) |
           (e & E_DEV ? PTE_PCD | PTE_PWT : 0) | (e & E_WC ? PTE_PWT : 0);
}

static inline uint64_t pt_of_block(uint64_t e, int i) { return e + ((uint64_t)i << 10); }       /* its i-th page */
static inline void pt_order(void) { __asm__ volatile ("fence w, w" : : : "memory"); }   /* stores before it seen by the walkers first */

#endif

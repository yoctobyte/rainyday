/* Rainyday riscv64: page table entries, for arch/common/vm.c: Sv39, 3 levels
   (riscv32: Sv32, 2 levels of 1024 entries, 32 bits each, the same bits).
   A program's top table has the kernel's half too, the same in all
   (vm_space_new). */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm/vm.h"
#include "../common/common.h"

#ifdef ARCH_PTE32
#define PT_ENTRIES    1024
#define PT_BITS       10
#define PT_TOP_SHIFT  22
#define PT_PD_SHIFT   22                /* (the top table itself; no huge pages: they would be of 4 MiB) */
#define SATP_MODE     (1UL << 31)       /* Sv32 */
#define PT_USER_SLOTS 512               /* of a program's top table */
#define PT_KERNEL_LOW KERNEL_LOW
#define PT_DIRECT_OWN                   /* riscv32's ram.c: vm_map_ram, arch_direct_map */
#else
#define PT_ENTRIES    512
#define PT_TOP_SHIFT  30
#define SATP_MODE     (8UL << 60)       /* Sv39 */
#define PT_USER_SLOTS 256
#define pt_direct (&boot_pgd[256])      /* the entries of the direct map's GiBs */
#endif
extern pte_t boot_pgd[PT_ENTRIES];      /* boot.S */
#define pt_kernel boot_pgd
pte_t vm_top_whole(int i);              /* vm.c: its entry, as before the image was made W^X */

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
#ifdef ARCH_PTE32
#define E_PBMT_NC 0UL                    /* (no room for a memory type) */
#define E_PBMT_IO 0UL
#else
#define E_PBMT_NC (1UL << 61)
#define E_PBMT_IO (2UL << 61)
#endif
/* A program's page that it may not touch (PROT_NONE): not valid, so that the
   kernel's copies with SUM fault on it as well; G, which no other entry of a
   program's has, says that there is a page */
#define E_KEPT E_G

extern int has_pbmt;                    /* memory types in the entry (Svpbmt); without: the platform's own */

static inline pte_t pt_leaf(uint64_t pa, uint64_t f, int user)
{
    pte_t e = (pte_t)(pa >> 12 << 10) | E_R | E_A | E_D;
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

static inline uint64_t pt_pa(uint64_t e) { return (e >> 10 & 0xFFFFFFFFFFFULL) << 12; }
static inline pte_t pt_table(uint64_t pa) { return (pte_t)(pa >> 12 << 10) | E_V; }
/* swap (vm.c): not valid, and W without R, which no page has: a swap entry's
   number */
static inline int pt_is_soft(uint64_t e) { return (e & (E_V | E_R | E_W)) == E_W; }
static inline int pt_there(uint64_t e) { return e && !pt_is_soft(e); }
static inline int pt_is_table(uint64_t e) { return (e & (E_V | E_R | E_W | E_X)) == E_V; }
static inline int pt_is_block(uint64_t e) { return (e & E_R) != 0; }    /* (every leaf has R) */

static inline uint64_t pt_flags(uint64_t e, int user)
{
    (void)user;
    if (!pt_there(e))
        return 0;
    return pt_pa(e) | PTE_P | (e & E_W ? PTE_W : 0) | (e & E_U ? PTE_U : 0) | (e & E_X ? 0 : PTE_NX) |
           (e & E_DEV ? PTE_PCD | PTE_PWT : 0) | (e & E_WC ? PTE_PWT : 0);
}

static inline pte_t pt_of_block(pte_t e, int i) { return e + ((pte_t)i << 10); }       /* its i-th page */
static inline void pt_order(void) { __asm__ volatile ("fence w, w" : : : "memory"); }   /* stores before it seen by the walkers first */

#ifdef ARCH_PTE32
static inline pte_t pt_soft(uint64_t val)
{
    uint32_t p = soft_pack(val);
    return p == ~0u ? 0 : p << 3 | E_W;
}
static inline uint64_t pt_soft_val(pte_t e) { return pt_is_soft(e) ? soft_unpack(e >> 3) : 0; }
#else
static inline pte_t pt_soft(uint64_t val) { return val >> 40 ? 0 : val << 10 | E_W; }
static inline uint64_t pt_soft_val(pte_t e) { return pt_is_soft(e) ? e >> 10 : 0; }
#endif
/* (A stays set, as a CPU may fault or not where it is clear: a page asked
   about is not valid, but U says still whose it is) */
static inline int pt_young(pte_t *e)
{
    if (!(*e & E_V))                    /* (asked before, or PROT_NONE) */
        return 0;
    *(volatile pte_t *)e &= ~E_V;
    return 1;
}
static inline int pt_used(pte_t *e)
{
    if ((*e & E_V) || !(*e & E_U))
        return 0;
    *(volatile pte_t *)e |= E_V;
    return 1;
}

#endif

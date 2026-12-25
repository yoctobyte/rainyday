/* Rainyday aarch64: page table entries (descriptors), for arch/common/vm.c:
   4 levels; a program's tables are its own (TTBR0), the kernel's (TTBR1,
   boot_pgd) are one set for all. */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm/vm.h"

extern uint64_t boot_pgd[512], direct_pud[512];         /* boot.S */
#define pt_kernel boot_pgd
#define pt_direct direct_pud            /* the entries of the direct map's GiBs */
#define PT_TOP_SHIFT  39
#define PT_USER_SLOTS 512               /* of a program's top table */

/* descriptors */
#define D_VALID (1UL << 0)
#define D_TABLE (1UL << 1)              /* a table; at the last level a page (without it a block) */
#define D_ATTR(n) ((uint64_t)(n) << 2)  /* MAIR's: 0 write-back, 1 device, 2 non-cacheable */
#define D_USER  (1UL << 6)              /* AP[1]: EL0 may */
#define D_RO    (1UL << 7)              /* AP[2] */
#define D_ISH   (3UL << 8)
#define D_AF    (1UL << 10)
#define D_NG    (1UL << 11)             /* not global: gone when TTBR0 changes hands */
extern uint64_t pt_kernel_ng;           /* D_NG with KPTI (vm.c), else 0 */
#define D_PXN   (1UL << 53)
#define D_UXN   (1UL << 54)
#define D_ADDR(e) ((e) & 0x0000FFFFFFFFF000UL)

/* mm/vm.h's flags as a descriptor's bits. A program's page is never the
   kernel's to run (PXN), the kernel's never a program's (UXN). PTE_NX
   without PTE_U, as with: what a program may not reach it may not run */
static inline uint64_t pt_hw(uint64_t f, int user)
{
    uint64_t d = D_VALID | D_AF | D_ISH;
    if (!(f & PTE_PS))
        d |= D_TABLE;
    if (f & PTE_PCD)
        d |= D_ATTR(1);
    else if (f & PTE_PWT)
        d |= D_ATTR(2);
    if (!(f & PTE_W))
        d |= D_RO;
    if (user)
        d |= D_NG | D_PXN | (f & PTE_U ? D_USER : 0) | (f & PTE_NX ? D_UXN : 0);
    else
        d |= D_UXN | pt_kernel_ng | (f & PTE_NX ? D_PXN : 0);
    return d;
}

static inline uint64_t pt_flags(uint64_t d, int user)
{
    if (!(d & D_VALID))
        return 0;
    uint64_t f = D_ADDR(d) | PTE_P;
    if (!(d & D_TABLE))
        f |= PTE_PS;
    if ((d & D_ATTR(7)) == D_ATTR(1))
        f |= PTE_PCD | PTE_PWT;
    else if ((d & D_ATTR(7)) == D_ATTR(2))
        f |= PTE_PWT;
    if (!(d & D_RO))
        f |= PTE_W;
    if (d & D_USER)
        f |= PTE_U;
    if (d & (user ? D_UXN : D_PXN))
        f |= PTE_NX;
    return f;
}

static inline uint64_t pt_leaf(uint64_t pa, uint64_t flags, int user) { return pa | pt_hw(flags, user); }
static inline uint64_t pt_table(uint64_t pa) { return pa | D_VALID | D_TABLE; }
static inline uint64_t pt_pa(uint64_t e) { return D_ADDR(e); }
static inline int pt_there(uint64_t e) { return (e & D_VALID) != 0; }
static inline int pt_is_table(uint64_t e) { return (e & (D_VALID | D_TABLE)) == (D_VALID | D_TABLE); }  /* (not at the last level) */
static inline int pt_is_block(uint64_t e) { return (e & (D_VALID | D_TABLE)) == D_VALID; }
static inline uint64_t pt_of_block(uint64_t e, int i) { return (e + (uint64_t)i * 4096) | D_TABLE; }    /* its i-th page */
static inline void pt_order(void) { __asm__ volatile ("dsb ishst" : : : "memory"); }    /* stores before it seen by the walkers first */

/* swap (vm.c): a swap entry's number in an entry that is not valid, and
   the access flag: an entry without it faults */
#define D_SOFT  (1ULL << 2)
static inline uint64_t pt_soft(uint64_t val) { return val >> 40 ? 0 : val << 12 | D_SOFT; }
static inline uint64_t pt_soft_val(uint64_t e) { return (e & (D_VALID | D_SOFT)) == D_SOFT ? e >> 12 : 0; }
static inline int pt_young(uint64_t *e)
{
    if (!(*e & D_AF))
        return 0;
    *(volatile uint64_t *)e &= ~D_AF;
    return 1;
}
static inline int pt_used(uint64_t *e)
{
    if (*e & D_AF)
        return 0;
    *(volatile uint64_t *)e |= D_AF;
    return 1;
}

#endif

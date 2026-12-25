/* Rainyday arm: page table entries (LPAE's descriptors, 64 bits as aarch64's
   and nearly the same), for arch/common/vm.c: 3 levels. A program's top table
   is a page of which 4 entries count (TTBR0, 2 of them used: 2 GiB). The
   kernel's, boot_pgd, is made alike, entries 2 and 3 its own; the CPU gets
   (TTBR1) the address of these two, as it wants a table of 2 for 2 GiB. */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm/vm.h"

extern uint64_t boot_pgd[512];          /* boot.S */
extern uint64_t boot_pmds[1024];        /* the level-2 entries of all the kernel's half */
#define pt_kernel boot_pgd
#define PT_TOP_SHIFT  30
#define PT_USER_SLOTS 2                 /* of a program's top table */
#define PT_KERNEL_LOW KERNEL_LOW
#define PT_DIRECT_OWN                   /* vm.c: vm_map_ram, arch_direct_map */

/* descriptors */
#define D_VALID (1ULL << 0)
#define D_TABLE (1ULL << 1)              /* a table; at the last level a page (without it a block) */
#define D_ATTR(n) ((uint64_t)(n) << 2)  /* MAIR's: 0 write-back, 1 device, 2 non-cacheable */
#define D_USER  (1ULL << 6)              /* AP[1]: EL0 may */
#define D_RO    (1ULL << 7)              /* AP[2] */
#define D_ISH   (3ULL << 8)
#define D_AF    (1ULL << 10)
#define D_NG    (1ULL << 11)             /* not global: gone when TTBR0 changes hands */
#define D_PXN   (1ULL << 53)
#define D_XN    (1ULL << 54)
#define D_ADDR(e) ((e) & 0x000000FFFFFFF000ULL)

/* mm/vm.h's flags as a descriptor's bits. A program's page is never the
   kernel's to run (PXN); XN keeps both from it */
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
        d |= D_NG | D_PXN | (f & PTE_U ? D_USER : 0) | (f & PTE_NX ? D_XN : 0);
    else if (f & PTE_U)                 /* (the kernel's half, for programs: kuser_init) */
        d |= D_USER | D_PXN;
    else if (f & PTE_NX)
        d |= D_XN | D_PXN;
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
    (void)user;
    if (d & D_XN)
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
    *(volatile uint32_t *)e &= ~(uint32_t)D_AF;       /* (its low half: in one store) */
    return 1;
}
static inline int pt_used(uint64_t *e)
{
    if (*e & D_AF)
        return 0;
    *(volatile uint32_t *)e |= (uint32_t)D_AF;
    return 1;
}

#endif

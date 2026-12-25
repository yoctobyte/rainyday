/* Rainyday mips: page table entries, 64 bits, for arch/common/vm.c: 3 levels, a
   top table's 4 entries of 1 GiB: a program's first two, and the kernel's
   last (boot_pgd; the third is the CPU's windows on the first 512 MiB,
   which no table describes). The TLB is filled by boot.S, from an entry's low
   word: shifted right by 6 it is what goes into EntryLo, so that the low 6
   bits are software's: rotated, so that E_NX lands on the CPU's XI, and the
   rest of the six must be zero (boot.S clears E_HUGE). What only this file
   asks is in the high word. An entry for a table is its address alone.

   E_NX is enforced where the CPU has the bit (cpu.c; a 24K has not, and
   ignores what is written there). */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm/vm.h"
#include "../common/common.h"

extern uint64_t boot_pgd[512];          /* boot.S */
#define pt_kernel boot_pgd
#define PT_DIRECT_FIXED 1
#define PT_TOP_SHIFT  30
#define PT_USER_SLOTS 2                 /* of a program's top table */
#define PT_KERNEL_LOW VMALLOC_BASE

#define E_P     (1ULL << 32)            /* there is a page (E_V missing: not for the program) */
#define E_USER  (1ULL << 33)
#define E_HUGE  (1ULL << 2)             /* 2 MiB (boot.S: a pair of 1 MiB pages) */
#define E_NX    (1ULL << 4)
#define E_G     (1ULL << 6)
#define E_V     (1ULL << 7)
#define E_D     (1ULL << 8)             /* may be written */
#define E_CCA(n) ((uint64_t)(n) << 9)   /* 2 uncached, 3 cached */

static inline uint64_t pt_leaf(uint64_t pa, uint64_t f, int user)
{
    /* (write-combining, PTE_PWT alone: uncached, as no number for it is common to all CPUs) */
    uint64_t e = pa | E_P | E_CCA(f & (PTE_PCD | PTE_PWT) ? 2 : 3);
    if (f & PTE_W)
        e |= E_D;
    if (f & PTE_NX)
        e |= E_NX;
    if (user)
        e |= f & PTE_U ? E_V | E_USER : 0;
    else
        e |= E_V | E_G;
    return e | (f & PTE_PS ? E_HUGE : 0);
}

static inline uint64_t pt_pa(uint64_t e) { return e & 0xFFFFF000u; }
static inline uint64_t pt_table(uint64_t pa) { return pa; }
#define E_SOFT  (1ULL << 34)            /* swap (vm.c): no page: a swap entry's number above; the CPU's word is 0 */
static inline int pt_there(uint64_t e) { return e && !(e & E_SOFT); }
static inline int pt_is_table(uint64_t e) { return e && !(e & E_P); }
static inline int pt_is_block(uint64_t e) { return (e & (E_P | E_HUGE)) == (E_P | E_HUGE); }

static inline uint64_t pt_flags(uint64_t e, int user)
{
    if (!(e & E_P))
        return 0;
    return pt_pa(e) | PTE_P | (e & E_D ? PTE_W : 0) | (e & E_USER ? PTE_U : 0) | (e & E_NX ? PTE_NX : 0) |
           (user && (e & E_HUGE) ? PTE_PS : 0) | ((e & E_CCA(7)) == E_CCA(2) ? PTE_PCD | PTE_PWT : 0);
}

static inline uint64_t pt_of_block(uint64_t e, int i) { return (e & ~E_HUGE) + (uint64_t)i * 4096; }   /* its i-th page */
static inline void pt_order(void) { __asm__ volatile ("sync" : : : "memory"); }

static inline uint64_t pt_soft(uint64_t val)
{
    uint32_t p = soft_pack(val);
    return p == ~0u ? 0 : (uint64_t)p << 35 | E_SOFT;
}
static inline uint64_t pt_soft_val(uint64_t e) { return e & E_SOFT ? soft_unpack((uint32_t)(e >> 35)) : 0; }
/* (no accessed bit: a page asked about is not valid, but the rest says
   still whose it is. In one store: the word the TLB is filled from) */
#define PT_LOW(e) ((volatile uint32_t *)(e) + (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__))
static inline int pt_young(uint64_t *e)
{
    if (!(*e & E_V))                    /* (asked before, or PROT_NONE) */
        return 0;
    *PT_LOW(e) &= ~(uint32_t)E_V;
    return 1;
}
static inline int pt_used(uint64_t *e)
{
    if ((*e & E_V) || !(*e & E_USER))
        return 0;
    *PT_LOW(e) |= (uint32_t)E_V;
    return 1;
}

#endif

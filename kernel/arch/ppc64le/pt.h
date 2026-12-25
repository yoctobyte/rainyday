/* Rainyday ppc64le: page table entries of the radix tree, for
   arch/common/vm.c: 4 levels; a program's tables are its own, the kernel's
   (boot_pgd) one set for all, reached as process 0's. The CPU reads the
   entries big-endian: E() makes the constants so, and no entry is looked at
   but through here. The top table has 8192 entries, 64 KiB, of which a
   program uses 256. */
#ifndef RAINYDAY_ARCH_PT_H
#define RAINYDAY_ARCH_PT_H

#include <stdint.h>
#include "../../mm.h"
#include "../../mm/vm.h"

extern uint64_t boot_pgd[8192], direct_pud[512];
#define pt_kernel boot_pgd
#define pt_direct direct_pud
#define PT_TOP_SHIFT  39
#define PT_USER_SLOTS 256
#define PT_DIRECT_FIXED                 /* (prom.c makes the direct map, from the tree) */
#define PT_OWN_ROOT                     /* a new top table: pt_root_alloc (vm.c) */
uint64_t pt_root_alloc(void);           /* zeroed; 0: no memory */
void pt_root_free(uint64_t pa);

#define E(v)    __builtin_bswap64(v)
#define E_V     (1UL << 63)
#define E_LEAF  (1UL << 62)             /* a page; without it a table */
#define E_LARGE (1UL << 9)              /* software's: 2 MiB */
#define E_THERE (1UL << 61)             /* software's: there is a page (not valid: PROT_NONE, which the
                                           kernel's copies must fault on too) */
#define E_R     (1UL << 8)              /* referenced, changed: set beforehand, or an access faults */
#define E_C     (1UL << 7)
#define E_NI    (2UL << 4)              /* a device's registers */
#define E_WC    (3UL << 4)              /* not cached, may be combined */
#define E_PRIV  (1UL << 3)
#define E_READ  (1UL << 2)
#define E_WRITE (1UL << 1)
#define E_EXEC  (1UL << 0)
#define E_ADDR  0x000FFFFFFFFFF000UL

extern char _etext[];                   /* (2 MiB-aligned: kernel.ld) */

static inline uint64_t pt_leaf(uint64_t pa, uint64_t f, int user)
{
    uint64_t e = pa | E_LEAF | E_THERE | E_R | E_READ | (f & PTE_PCD ? E_NI : f & PTE_PWT ? E_WC : 0);
    if (f & PTE_W)
        e |= E_WRITE | E_C;
    if (!(f & PTE_NX))
        e |= E_EXEC;
    if (user) {
        e |= f & PTE_U ? E_V : 0;
    } else {
        e |= E_V | E_PRIV;
        /* the direct map's part with the kernel's code, and the one with the interrupts' */
        if ((f & PTE_PS) && (pa < 2UL << 20 || (pa >= kernel_delta && pa < image_phys(_etext))))
            e = (e & ~(E_WRITE | E_C)) | E_EXEC;
    }
    return E(e | (f & PTE_PS ? E_LARGE : 0));
}

static inline uint64_t pt_pa(uint64_t e) { return E(e) & E_ADDR; }
static inline uint64_t pt_table(uint64_t pa) { return E(pa | E_V | 9); }        /* 2^9 entries */
#define E_SOFT  (1UL << 10)             /* swap (vm.c): not valid, no page: a swap entry's number */
static inline int pt_there(uint64_t e) { return e && !(e & E(E_SOFT)); }
static inline int pt_is_table(uint64_t e) { return e && !(e & E(E_LEAF)); }
static inline int pt_is_block(uint64_t e) { return (e & E(E_LEAF)) != 0; }      /* (not at the last level) */

static inline uint64_t pt_flags(uint64_t raw, int user)
{
    uint64_t e = E(raw);
    if (!(e & E_LEAF))
        return 0;
    return (e & E_ADDR) | PTE_P | (e & E_WRITE ? PTE_W : 0) | (user && (e & E_V) ? PTE_U : 0) |
           (e & E_EXEC ? 0 : PTE_NX) | (e & E_LARGE ? PTE_PS : 0) |
           ((e & E_WC) == E_NI ? PTE_PCD | PTE_PWT : (e & E_WC) == E_WC ? PTE_PWT : 0);
}

static inline uint64_t pt_of_block(uint64_t e, int i) { return E((E(e) & ~E_LARGE) + (uint64_t)i * 4096); }
static inline void pt_order(void) { __asm__ volatile ("ptesync" : : : "memory"); }

static inline uint64_t pt_soft(uint64_t val) { return val >> 40 ? 0 : E(val << 12 | E_SOFT); }
static inline uint64_t pt_soft_val(uint64_t e) { return e & E(E_SOFT) ? E(e) >> 12 : 0; }
/* the referenced bit: without it an access faults, or the CPU sets it
   (and E_C), so it is changed as the CPU does */
static inline int pt_young(uint64_t *e) { return (__atomic_fetch_and(e, ~E(E_R), __ATOMIC_RELAXED) & E(E_R)) != 0; }
static inline int pt_used(uint64_t *e) { return !(__atomic_fetch_or(e, E(E_R), __ATOMIC_RELAXED) & E(E_R)); }

#endif

/* bar_region (kernel/dev/vfio.c), a gated device's mmap: an offset and
   length it accepts are a BAR's own pages, page-aligned, and the address
   it gives with len bytes stays within the BAR's pages (its size rounded
   up to a page: a small BAR is mapped alone in its page, ticket 0034). A
   write-combining alias only of a prefetchable BAR. Any gate: BAR sizes
   powers of two (as PCI makes them) or 0 (none), each at an address
   aligned to its size below 2^52. */
#include "../../kernel/dev/vfio.c"

uint64_t nondet_u64(void);
int nondet_int(void);
uint32_t nondet_u32(void);

void harness(void)
{
    struct gate g;
    for (int i = 0; i < 6; i++) {
        int sh = nondet_int();
        __CPROVER_assume(sh >= 0 && sh <= 63);
        g.bar_size[i] = nondet_int() ? 0 : 1ULL << sh;
        g.bar_pa[i] = nondet_u64();     /* aligned to its size, below 2^52 (x86's widest physical address) */
        __CPROVER_assume(g.bar_pa[i] < (1ULL << 52) && (!g.bar_size[i] || g.bar_pa[i] % g.bar_size[i] == 0));
        g.bar_mmap[i] = nondet_int();
        g.vbar_flags[i] = nondet_u32();
    }
    uint64_t off = nondet_u64(), len = nondet_u64();
    int wc = 7;
    uint64_t pa = bar_region(&g, off, len, &wc);
    __CPROVER_assert(wc == 0 || wc == 1, "wc a truth value");
    if (!pa)
        return;
    int i = (int)(off >> SHIFT), alias = i >= RAINYDAY_VFIO_WC_INDEX(0);
    if (alias)
        i -= RAINYDAY_VFIO_WC_INDEX(0);
    uint64_t o = off & ((1ULL << SHIFT) - 1);
    __CPROVER_assert(i >= 0 && i <= 5 && g.bar_size[i] && g.bar_mmap[i], "a BAR that is there and mappable");
    __CPROVER_assert(o % PAGE_SIZE == 0, "on a page");
    __CPROVER_assert(pa == g.bar_pa[i] + o, "its address");
    __CPROVER_assert((unsigned __int128)o + len <= ((unsigned __int128)g.bar_size[i] + PAGE_SIZE - 1) / PAGE_SIZE * PAGE_SIZE,
                     "within the BAR's pages");
    __CPROVER_assert(wc == alias, "write-combining exactly for the alias");
    __CPROVER_assert(!wc || (g.vbar_flags[i] & PCI_BAR_PREFETCH), "write-combining only prefetchable");
}

/* Rainyday ppc64le: RTAS, the firmware's services that stay (PAPR): and what is
   only a call away: PCI's configuration space, the battery-backed clock. */
#include <stdint.h>
#include <stdarg.h>
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "asm/pci.h"
#include "asm/rtc.h"
#include "ppc64.h"

static uint32_t be(uint32_t v) { return __builtin_bswap32(v); }

int rtas_token(const char *name)
{
    int l, n = fdt_path("/rtas");
    return n >= 0 && rtas_entry && fdt_prop(n, name, &l) ? (int)fdt_u32(n, name, 0) : -1;
}

/* (one at a time: under the big lock) */
int rtas_call(int token, int nargs, int nret, uint32_t *out, ...)
{
    static uint32_t a[16] __attribute__((aligned(64)));
    if (token == -1)
        return -1;
    uint32_t in[8];
    va_list ap;
    va_start(ap, out);
    for (int i = 0; i < nargs; i++)
        in[i] = va_arg(ap, uint32_t);
    va_end(ap);
    for (int again = 0; ; again++) {
        a[0] = be((uint32_t)token);
        a[1] = be((uint32_t)nargs);
        a[2] = be((uint32_t)nret);
        for (int i = 0; i < nargs; i++)
            a[3 + i] = be(in[i]);
        for (int i = 0; i < nret; i++)
            a[3 + nargs + i] = 0;
        fw_enter(a, rtas_entry, rtas_base);
        int r = (int)be(a[3 + nargs]);
        if ((r == -2 || (r >= 9900 && r <= 9905)) && again < 1000000)
            continue;                   /* (busy) */
        for (int i = 1; out && i < nret; i++)
            out[i - 1] = be(a[3 + nargs + i]);
        return r;
    }
}

/* ---- the clock on the board ---- */

int64_t rtc_fw_get(void)
{
    uint32_t v[7];
    if (rtas_call(rtas_token("get-time-of-day"), 0, 8, v) != 0)
        return -1;
    return days_from_civil_k(v[0], v[1], v[2]) * 86400 + v[3] * 3600 + v[4] * 60 + v[5];
}

void rtc_fw_set(const int t[6])
{
    rtas_call(rtas_token("set-time-of-day"), 7, 1, 0, (uint32_t)t[0], (uint32_t)t[1], (uint32_t)t[2],
              (uint32_t)t[3], (uint32_t)t[4], (uint32_t)t[5], 0u);
}

/* ---- PCI ---- */

uint32_t pci_buid_hi, pci_buid_lo;
static int cfg_read, cfg_write;

static uint32_t cfg_addr(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    return (uint32_t)(off & 0xF00) << 20 | (uint32_t)bus << 16 | (uint32_t)dev << 11 | (uint32_t)fn << 8 | (off & 0xFC);
}

uint32_t pci_host_read(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    uint32_t v;
    return rtas_call(cfg_read, 4, 2, &v, cfg_addr(bus, dev, fn, off), pci_buid_hi, pci_buid_lo, 4u) == 0 ? v : 0xFFFFFFFFu;
}

void pci_host_write(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v)
{
    rtas_call(cfg_write, 5, 1, 0, cfg_addr(bus, dev, fn, off), pci_buid_hi, pci_buid_lo, 4u, v);
}

#define H_PUT_TCE_INDIRECT 0x13C

/* The bridge's table with bigger pages, for all of RAM (PAPR's dynamic DMA
   windows): the default one goes, and the one made in its place lies at 0
   too. shift: the page's; 0 done, else the default window is back. */
static int big_window(int node, uint64_t top, uint64_t *liobn, uint64_t *size, int *shift)
{
    int l, e;
    const uint8_t *w = fdt_prop(node, "ibm,ddw-applicable", &l), *x = fdt_prop(node, "ibm,ddw-extensions", &e);
    if (!w || l < 12 || !x || e < 8 || fdt_cells(x, 1) < 1)
        return -1;                      /* (without a way back it is not tried) */
    int query = (int)fdt_cells(w, 1), create = (int)fdt_cells(w + 4, 1), take = (int)fdt_cells(w + 8, 1);
    int reset = (int)fdt_cells(x + 4, 1);
    uint32_t at = 0, q[4], c[3];        /* (a function of the bridge's, whichever there is) */
    for (uint32_t dev = 0; dev < 32 && !at; dev++)
        if ((pci_host_read(0, (uint8_t)dev, 0, 0) & 0xFFFF) != 0xFFFF)
            at = dev << 11;
    if (rtas_call(query, 3, 5, q, at, pci_buid_hi, pci_buid_lo) != 0)
        return -1;
    *shift = q[2] & 4 ? 24 : q[2] & 2 ? 16 : 0;     /* (16 MiB, 64 KiB) */
    int bits = 63 - __builtin_clzll(top - 1) + 1;
    if (!*shift || bits < *shift)
        return -1;
    if (rtas_call(take, 1, 1, 0, (uint32_t)*liobn) != 0)
        return -1;
    if (rtas_call(create, 5, 4, c, at, pci_buid_hi, pci_buid_lo, (uint32_t)*shift, (uint32_t)bits) == 0 && !c[1] && !c[2]) {
        *liobn = c[0];
        *size = 1ULL << bits;
        return 0;
    }
    if (rtas_call(reset, 3, 1, 0, at, pci_buid_hi, pci_buid_lo) != 0)
        kprintf("pci: the DMA window did not come back\n");
    return -1;
}

/* What a device's DMA reaches is what the bridge's table (TCEs, a page each)
   says: RAM at its own address, all of it if the window has room or a
   bigger one can be had. (virtio does not go through it.) */
static void dma_window(int node)
{
    static uint64_t list[512] __attribute__((aligned(4096)));
    int l, shift = 12;
    const uint8_t *w = fdt_prop(node, "ibm,dma-window", &l);
    if (!w || l < 20)
        return;
    uint64_t liobn = fdt_cells(w, 1), first = fdt_cells(w + 4, 2), size = fdt_cells(w + 12, 2), top = 0;
    for (int n = fdt_next(0); n >= 0; n = fdt_next(n)) {
        uint64_t a, s;
        const char *type = fdt_prop(n, "device_type", &l);
        if (type && strcmp(type, "memory") == 0 && fdt_reg(n, 0, &a, &s) == 0 && a + s > top)
            top = a + s;
    }
    if (first)
        return;
    if (top > size && big_window(node, top, &liobn, &size, &shift) < 0)
        shift = 12;
    uint64_t pages = (top < size ? top : size) >> shift;
    for (uint64_t i = 0, n; i < pages; i += n) {
        n = pages - i < 512 ? pages - i : 512;
        for (uint64_t k = 0; k < n; k++)
            list[k] = __builtin_bswap64((i + k) << shift | 3);
        if (hcall(H_PUT_TCE_INDIRECT, liobn, i << shift, image_phys(list), n, 0) != 0) {
            kprintf("pci: no DMA past %#llx\n", (unsigned long long)(i << shift));
            return;
        }
    }
    if (top > size)
        kprintf("pci: DMA reaches the first %llu MiB of RAM only (virtio: all)\n", (unsigned long long)size >> 20);
    else if (shift != 12)
        kprintf("pci: DMA reaches all %llu MiB of RAM, by pages of %d KiB\n", (unsigned long long)top >> 20, 1 << (shift - 10));
}

int pci_host(int *bus_max)
{
    int l, node = -1;
    for (int n = fdt_next(0); n >= 0 && node < 0; n = fdt_next(n)) {
        const char *type = fdt_prop(n, "device_type", &l);
        if (type && strcmp(type, "pci") == 0 && fdt_is(n, "IBM,Logical_PHB"))
            node = n;
    }
    const void *reg = node < 0 ? 0 : fdt_prop(node, "reg", &l);
    cfg_read = rtas_token("ibm,read-pci-config");
    cfg_write = rtas_token("ibm,write-pci-config");
    if (!reg || l < 8 || cfg_read < 0 || cfg_write < 0)
        return -1;
    pci_buid_hi = (uint32_t)fdt_cells(reg, 1);
    pci_buid_lo = (uint32_t)fdt_cells((const uint8_t *)reg + 4, 1);
    *bus_max = 255;
    dma_window(node);
    return node;
}

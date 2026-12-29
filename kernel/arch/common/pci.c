/* Rainyday: PCI behind a host bridge the device tree tells of (ecam.c, or the
   arch's own way to configuration space): what a PC's firmware does
   before a kernel looks: bus numbers, the BARs, the bridges' windows, each
   function's interrupt line. All of it here, once, before the first scan;
   dev/pci.c then finds everything as on a PC.

   Where the BARs go: from the bottom of each of the host bridge's ranges
   up, in bus order, so that all behind a bridge lies together, in its
   window. Large 64-bit prefetchable ones (a GPU's memory) in the range
   above 4 GiB. Only ranges where a bus address is the CPU's are used, as
   the drivers take a BAR for the address to map. */
#include <stdint.h>
#include "asm/pci.h"
#include "asm/io.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../dev/pci.h"
#include "../../dev/iommu.h"
#include "common.h"

#define HIGH_FROM (64UL << 20)          /* a BAR this large goes above 4 GiB if it can */
#define HOT_MEM   (2UL << 20)           /* room behind an empty bridge (a hotplug slot) */

static int node = -1;                   /* the host bridge's */
static int last_bus = -1;               /* the highest bus reachable; those past it are not looked at */
static int bus_max;
#ifdef ARCH_PCI_OFFSET
uint64_t pci_mem_offset;                /* what the CPU adds to a bus address below 4 GiB (asm/pci.h) */
#endif

uint32_t pci_cfg_read_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    return bus > last_bus ? 0xFFFFFFFFu : pci_host_read(bus, dev, fn, off);
}

void pci_cfg_write_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v)
{
    if (bus <= last_bus)
        pci_host_write(bus, dev, fn, off, v);
}

uint32_t pci_cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    return pci_cfg_read_ext(bus, dev, fn, off);
}

void pci_cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v)
{
    pci_cfg_write_ext(bus, dev, fn, off, v);
}

/* ---- the host bridge's ranges ---- */

enum { IO, MEM, HIGH, NRANGE };
static struct { uint64_t next, end; } room[NRANGE];     /* bus addresses; next == end: none */

static void ranges_read(void)
{
    int n;
    const uint8_t *r = fdt_prop(node, "ranges", &n);
    /* { flags, address (2 cells), the CPU's (the parent's cells), size (2) } */
    int pc = (int)fdt_u32(fdt_parent(node), "#address-cells", 2), w = (3 + pc + 2) * 4;
    for (int i = 0; r && (i + 1) * w <= n; i++, r += w) {
        uint32_t kind = (uint32_t)fdt_cells(r, 1) >> 24 & 3;
        uint64_t bus = fdt_cells(r + 4, 2), cpu = fdt_cells(r + 12, pc), size = fdt_cells(r + 12 + pc * 4, 2);
        if (kind == 1 && !pci_io) {
            /* (a range from a port on: the ports below it, the machine's own, are right before it) */
            if (bus + size > 0x10000 && bus < 0x10000)
                size = 0x10000 - bus;
            if (bus >= 0xC000 || cpu < bus || !(pci_io = ioremap(cpu - bus, bus + size)))
                continue;
            room[IO].next = bus > 0x1000 ? bus : 0x1000;        /* (0: "no address"; the first of it left to old devices) */
            room[IO].end = 0xC000;      /* (dev/pci.c's hotplug has the rest) */
        } else if (kind >= 2) {
            int k = bus + size <= 1ULL << 32 ? MEM : HIGH;
            if (room[k].end)
                continue;
            if (bus != cpu) {
#ifdef ARCH_PCI_OFFSET
                if (k != MEM)
                    continue;
                pci_mem_offset = cpu - bus;
#else
                continue;
#endif
            }
            room[k].next = bus;
            room[k].end = bus + size;
        }
    }
}

static int take(int k, uint64_t size, uint64_t *at)
{
    uint64_t a = (room[k].next + size - 1) & ~(size - 1);
    if (!room[k].end || a + size > room[k].end || a < room[k].next)
        return -1;
    room[k].next = a + size;
    *at = a;
    return 0;
}

/* ---- the functions ---- */

static void bars(uint8_t bus, uint8_t dev, uint8_t fn, int n)
{
    uint32_t cmd = pci_cfg_read32(bus, dev, fn, 4) & 0xFFFF;
    pci_cfg_write32(bus, dev, fn, 4, cmd & ~7u);        /* (decoding nothing, no DMA, meanwhile) */
    for (int i = 0; i < n; i++) {
        uint8_t off = (uint8_t)(0x10 + 4 * i);
        pci_cfg_write32(bus, dev, fn, off, 0xFFFFFFFFu);
        uint32_t lo = pci_cfg_read32(bus, dev, fn, off), hi = 0xFFFFFFFFu;
        int io = lo & 1, wide = !io && (lo & 6) == 4;
        pci_cfg_write32(bus, dev, fn, off, 0);
        if (wide) {
            pci_cfg_write32(bus, dev, fn, (uint8_t)(off + 4), 0xFFFFFFFFu);
            hi = pci_cfg_read32(bus, dev, fn, (uint8_t)(off + 4));
            pci_cfg_write32(bus, dev, fn, (uint8_t)(off + 4), 0);
        }
        uint64_t mask = io ? 0xFFFFFFFFFFFF0000UL | (lo & 0xFFFCu) : (uint64_t)hi << 32 | (lo & ~0xFu);
        if (!lo || !(mask & (io ? 0xFFFCu : ~0UL)))
            continue;                   /* (not there) */
        uint64_t size = mask & -mask, at;
        int first = io ? IO : wide && (lo & 8) && size >= HIGH_FROM ? HIGH : MEM;
        if (take(first, size, &at) < 0 && (first != HIGH || take(MEM, size, &at) < 0)) {
            kprintf("pci: %02x:%02x.%x BAR%d (%llu bytes): no room\n", bus, dev, fn, i, (unsigned long long)size);
        } else {
            pci_cfg_write32(bus, dev, fn, off, (uint32_t)at);
            if (wide)
                pci_cfg_write32(bus, dev, fn, (uint8_t)(off + 4), (uint32_t)(at >> 32));
        }
        i += wide;
    }
    pci_cfg_write32(bus, dev, fn, 4, cmd & ~7u);        /* (a driver turns on what it uses) */
}

/* the interrupt line for pin (1..4) of a device on the root bus:
   the tree's interrupt-map; -1: none */
static int line_of(int dev, int pin)
{
    int n, m;
    const uint8_t *map = fdt_prop(node, "interrupt-map", &n), *mask = fdt_prop(node, "interrupt-map-mask", &m);
    if (!map)
        return acpi_root_line(dev, pin - 1);
    if (!map || !mask || m < 16)
        return -1;
    uint32_t addr = (uint32_t)dev << 11 & (uint32_t)fdt_cells(mask, 1);
    uint32_t want = (uint32_t)pin & (uint32_t)fdt_cells(mask + 12, 1);
    /* { address (3 cells), pin, the controller, its address, its interrupt } */
    for (int at = 0; at + 20 <= n;) {
        int ctl = fdt_phandle((uint32_t)fdt_cells(map + at + 16, 1));
        int ac = (int)fdt_u32(ctl, "#address-cells", 0), ic = (int)fdt_u32(ctl, "#interrupt-cells", 0);
        int len = 20 + (ac + ic) * 4;
        if (ctl < 0 || ic < 1 || ic > 3 || at + len > n)
            return -1;
        if ((uint32_t)fdt_cells(map + at, 1) == addr && (uint32_t)fdt_cells(map + at + 12, 1) == want) {
            uint32_t c[3];
            int level;
            for (int k = 0; k < ic; k++)
                c[k] = (uint32_t)fdt_cells(map + at + 20 + (ac + k) * 4, 1);
            return irq_spec(c, ic, &level);
        }
        at += len;
    }
    return -1;
}

/* a function that came after the scan: its pin turned by each bridge above
   it (the PCI-to-PCI bridge specification), the root's line for that */
void pci_line_set(const struct pci_dev *d)
{
    uint32_t line = pci_cfg_read32(d->bus, d->dev, d->fn, 0x3C);
    int pin = line >> 8 & 0xFF, bus = d->bus, dev = d->dev, irq = -1;
    for (int hops = 0; bus && hops < 16; hops++) {
        int up = -1;
        pin = pin ? (pin - 1 + dev) % 4 + 1 : 0;
        for (int b = 0; b < bus && up < 0; b++)
            for (int s = 0; s < 32 * 8 && up < 0; s++)
                if ((pci_cfg_read32((uint8_t)b, (uint8_t)(s / 8), (uint8_t)(s % 8), 0) & 0xFFFF) != 0xFFFF &&
                    (pci_cfg_read32((uint8_t)b, (uint8_t)(s / 8), (uint8_t)(s % 8), 0x0C) >> 16 & 0x7F) == 1 &&
                    (int)(pci_cfg_read32((uint8_t)b, (uint8_t)(s / 8), (uint8_t)(s % 8), 0x18) >> 8 & 0xFF) == bus) {
                    up = b;
                    dev = s / 8;
                }
        if (up < 0)
            return;
        bus = up;
    }
    if (pin >= 1 && pin <= 4 && !bus)
        irq = line_of(dev, pin);
    pci_cfg_write32(d->bus, d->dev, d->fn, 0x3C, (line & ~0xFFu) | (irq > 0 && irq < 255 ? (uint32_t)irq : 0xFF));
}

/* everything on bus; swizzle: what a pin of its devices becomes at the root
   (rdev the device there; -1: this is the root bus) */
static void setup_bus(uint8_t bus, int rdev, int turn)
{
    for (int dev = 0; dev < 32; dev++)
        for (int fn = 0; fn < 8; fn++) {
            uint8_t d = (uint8_t)dev, f = (uint8_t)fn;
            uint32_t id = pci_cfg_read32(bus, d, f, 0);
            if ((id & 0xFFFF) == 0xFFFF) {
                if (fn == 0)
                    break;
                continue;
            }
            uint32_t type = pci_cfg_read32(bus, d, f, 0x0C) >> 16 & 0xFF;
            int bridge = (type & 0x7F) == 1;
            bars(bus, d, f, bridge ? 2 : (type & 0x7F) ? 0 : 6);

            uint32_t line = pci_cfg_read32(bus, d, f, 0x3C);
            int pin = line >> 8 & 0xFF, irq = -1;
            if (pin >= 1 && pin <= 4)
                irq = rdev < 0 ? line_of(dev, pin) : line_of(rdev, (pin - 1 + dev + turn) % 4 + 1);
            pci_cfg_write32(bus, d, f, 0x3C, (line & ~0xFFu) | (irq > 0 && irq < 255 ? (uint32_t)irq : 0xFF));

            if (bridge && last_bus < bus_max) {
                uint8_t sub = (uint8_t)++last_bus;
                pci_cfg_write32(bus, d, f, 0x18, bus | (uint32_t)sub << 8 | 0xFFu << 16);
                /* its windows: what is taken while its bus is set up */
                uint64_t from[NRANGE], to[NRANGE];
                static const uint64_t grain[NRANGE] = { 0x1000, 1u << 20, 1u << 20 };
                for (int k = 0; k < NRANGE; k++)
                    from[k] = room[k].next = (room[k].next + grain[k] - 1) & ~(grain[k] - 1);
                setup_bus(sub, rdev < 0 ? dev : rdev, rdev < 0 ? 0 : dev + turn);
                if (room[MEM].next == from[MEM] && from[MEM] + HOT_MEM <= room[MEM].end)
                    room[MEM].next += HOT_MEM;
                for (int k = 0; k < NRANGE; k++)
                    to[k] = room[k].next = (room[k].next + grain[k] - 1) & ~(grain[k] - 1);
                pci_cfg_write32(bus, d, f, 0x18, bus | (uint32_t)sub << 8 | (uint32_t)last_bus << 16);
                /* (base past limit: closed) */
                uint32_t io = to[IO] > from[IO] ? (uint32_t)(from[IO] >> 8 & 0xF0) | (uint32_t)((to[IO] - 1) & 0xF000) : 0x00F0;
                pci_cfg_write32(bus, d, f, 0x1C, io);
                pci_cfg_write32(bus, d, f, 0x30, 0);
                pci_cfg_write32(bus, d, f, 0x20, to[MEM] > from[MEM] ?
                                (uint32_t)(from[MEM] >> 16 & 0xFFF0) | (uint32_t)((to[MEM] - 1) & 0xFFF00000u) : 0x0000FFF0);
                int high = to[HIGH] > from[HIGH];
                pci_cfg_write32(bus, d, f, 0x24, high ?
                                (uint32_t)(from[HIGH] >> 16 & 0xFFF0) | (uint32_t)((to[HIGH] - 1) & 0xFFF00000u) : 0x0000FFF0);
                pci_cfg_write32(bus, d, f, 0x28, high ? (uint32_t)(from[HIGH] >> 32) : 0);
                pci_cfg_write32(bus, d, f, 0x2C, high ? (uint32_t)((to[HIGH] - 1) >> 32) : 0);
                /* it passes I/O, memory and its devices' DMA on */
                pci_cfg_write32(bus, d, f, 4, (pci_cfg_read32(bus, d, f, 4) & 0xFFFF) | 7);
            }
            if (fn == 0 && !(type & 0x80))
                break;                  /* (a single function) */
        }
}

/* ---- a firmware's addresses, kept ---- */

/* The memory below 4 GiB the root passes on, where ACPI says it; and what of
   it is given out, from the lowest to the highest */
static uint64_t fw_lo, fw_end, fw_first = ~0ULL, fw_last;

void pci_firmware_range(uint64_t base, uint64_t len)
{
    if (!fw_end && len && base + len <= 1ULL << 32) {
        fw_lo = base;
        fw_end = base + len;
    }
}

static void fw_used(uint64_t at, uint64_t size)
{
    if (at < fw_lo || at >= fw_end)
        return;
    if (at < fw_first)
        fw_first = at;
    if (at + size > fw_last)
        fw_last = at + size;
}

/* the BARs of a function that decodes nothing now */
static void fw_bars(uint8_t bus, uint8_t d, uint8_t f, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t off = (uint8_t)(0x10 + 4 * i);
        uint32_t was = pci_cfg_read32(bus, d, f, off), high = 0;
        if (was & 1)
            continue;
        if ((was & 6) == 4) {
            high = pci_cfg_read32(bus, d, f, (uint8_t)(off + 4));
            i++;
        }
        if (!(was & ~0xFu) || high)
            continue;
        pci_cfg_write32(bus, d, f, off, 0xFFFFFFFFu);
        uint32_t mask = pci_cfg_read32(bus, d, f, off) & ~0xFu;
        pci_cfg_write32(bus, d, f, off, was);
        fw_used(was & ~0xFu, mask & -mask);
    }
}

/* a bridge's memory window (its register 0x20) is open; 0: never written */
static int fw_open(uint32_t w)
{
    return (w & 0xFFF0) && (w & 0xFFF0) <= (w >> 16 & 0xFFF0);
}

/* the root's bridges with nothing behind them and no window (a slot that is
   empty: not every firmware leaves room for what comes later) get one, past
   all that is given out, or before it */
static void fw_slots(void)
{
    if (!fw_end)                        /* (ACPI did not say) */
        return;
    uint64_t at = fw_last ? (fw_last + 0xFFFFF) & ~0xFFFFFULL : fw_lo, end = fw_end;
    if (fw_last && at + 32 * HOT_MEM > end && fw_first - fw_lo > end - at) {
        at = (fw_lo + 0xFFFFF) & ~0xFFFFFULL;
        end = fw_first;
    }
    for (int dev = 0; dev < 32; dev++)
        for (int fn = 0; fn < 8; fn++) {
            uint8_t d = (uint8_t)dev, f = (uint8_t)fn;
            if ((pci_cfg_read32(0, d, f, 0) & 0xFFFF) == 0xFFFF)
                continue;
            uint32_t sub = pci_cfg_read32(0, d, f, 0x18) >> 8 & 0xFF;
            if ((pci_cfg_read32(0, d, f, 0x0C) >> 16 & 0x7F) != 1 || !sub || fw_open(pci_cfg_read32(0, d, f, 0x20)) ||
                (pci_cfg_read32((uint8_t)sub, 0, 0, 0) & 0xFFFF) != 0xFFFF || at + HOT_MEM > end)
                continue;
            pci_cfg_write32(0, d, f, 0x20, (uint32_t)(at >> 16 & 0xFFF0) | (uint32_t)((at + HOT_MEM - 1) & 0xFFF00000u));
            at += HOT_MEM;
        }
}

/* everything on bus as the firmware set it up ("linux,pci-probe-only": it
   gave the addresses out, and did not say which are free) */
static void keep_bus(uint8_t bus, int rdev, int turn)
{
    for (int dev = 0; dev < 32; dev++)
        for (int fn = 0; fn < 8; fn++) {
            uint8_t d = (uint8_t)dev, f = (uint8_t)fn;
            if ((pci_cfg_read32(bus, d, f, 0) & 0xFFFF) == 0xFFFF) {
                if (fn == 0)
                    break;
                continue;
            }
            uint32_t type = pci_cfg_read32(bus, d, f, 0x0C) >> 16 & 0xFF, cmd = pci_cfg_read32(bus, d, f, 4) & 0xFFFF;
            uint32_t line = pci_cfg_read32(bus, d, f, 0x3C);
            int pin = line >> 8 & 0xFF, irq = -1;
            if (pin >= 1 && pin <= 4)
                irq = rdev < 0 ? line_of(dev, pin) : line_of(rdev, (pin - 1 + dev + turn) % 4 + 1);
            pci_cfg_write32(bus, d, f, 0x3C, (line & ~0xFFu) | (irq > 0 && irq < 255 ? (uint32_t)irq : 0xFF));
            if ((type & 0x7F) == 1) {
                uint32_t b = pci_cfg_read32(bus, d, f, 0x18), w = pci_cfg_read32(bus, d, f, 0x20);
                pci_cfg_write32(bus, d, f, 4, cmd & ~7u);
                fw_bars(bus, d, f, 2);
                pci_cfg_write32(bus, d, f, 4, cmd);
                if (fw_open(w))
                    fw_used((uint64_t)(w & 0xFFF0) << 16, ((uint64_t)((w >> 16 & 0xFFF0) - (w & 0xFFF0)) << 16) + 0x100000);
                uint8_t sub = (uint8_t)(b >> 8), top = (uint8_t)(b >> 16);
                if (sub > bus && top >= sub && top <= bus_max) {
                    if (top > last_bus)
                        last_bus = top;
                    pci_cfg_write32(bus, d, f, 4, cmd | 7);
                    keep_bus(sub, rdev < 0 ? dev : rdev, rdev < 0 ? 0 : dev + turn);
                }
            } else {
                pci_cfg_write32(bus, d, f, 4, cmd & ~7u);       /* (a driver turns on what it uses) */
                fw_bars(bus, d, f, (type & 0x7F) ? 0 : 6);
                for (int i = 0; i < 6 && !(type & 0x7F) && !pci_io; i++) {      /* no way to the I/O ports: none given */
                    uint32_t b = pci_cfg_read32(bus, d, f, (uint8_t)(0x10 + 4 * i));
                    if (b & 1)
                        pci_cfg_write32(bus, d, f, (uint8_t)(0x10 + 4 * i), 0);
                    else if ((b & 6) == 4)
                        i++;            /* (its upper half) */
                }
            }
            if (fn == 0 && !(type & 0x80))
                break;
        }
}

int pci_cfg_present(void)
{
    static int is = -1;
    if (is >= 0)
        return is;
    is = 0;
    node = pci_host(&bus_max);
    if (node < 0)
        return 0;
    ranges_read();
    last_bus = 0;
    if (fdt_u32(fdt_path("/chosen"), "linux,pci-probe-only", 0))
        keep_bus(0, -1, 0);
    else
        setup_bus(0, -1, 0);
    fw_slots();
    is = 1;
    return 1;
}

void pci_msi_message(const struct pci_dev *d, int vec, uint64_t *address, uint32_t *data)
{
    /* the function as the interrupt controller knows it: the tree's msi-map,
       { first function, the controller, its number there, how many } */
    uint32_t rid = (uint32_t)d->bus << 8 | (uint32_t)d->dev << 3 | d->fn, dev = rid;
    int n;
    const uint8_t *m = fdt_prop(node, "msi-map", &n);
    uint32_t masked = rid & fdt_u32(node, "msi-map-mask", 0xFFFFFFFFu);
    for (int i = 0; m && (i + 1) * 16 <= n; i++) {
        uint32_t first = (uint32_t)fdt_cells(m + i * 16, 1), count = (uint32_t)fdt_cells(m + i * 16 + 12, 1);
        if (masked >= first && masked - first < count) {
            dev = masked - first + (uint32_t)fdt_cells(m + i * 16 + 8, 1);
            break;
        }
    }
    *address = 0;
    *data = 0;
    int r = msi_message(dev, vec, address, data);
    iommu_msi_address(d, address);
    if (r < 0)
        kprintf("pci: %02x:%02x.%x: no message interrupt (%d)\n", d->bus, d->dev, d->fn, r);
}

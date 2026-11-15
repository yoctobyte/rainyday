/* Gibux: PCI devices: finding them, their capabilities, BARs and
   interrupts. The arch provides configuration-space access and the MSI
   message (asm/pci.h). */
#include <stdint.h>
#include "pci.h"
#include "asm/pci.h"
#include "asm/irq.h"
#include "asm/io.h"
#include "../mm.h"
#include "../acpi/acpi.h"

static uint32_t cfg(const struct pci_dev *d, uint8_t off)
{
    return pci_cfg_read32(d->bus, d->dev, d->fn, off);
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off)
{
    return cfg(d, off);
}

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    pci_cfg_write32(d->bus, d->dev, d->fn, off, v);
}

/* pci=off on the command line, or no configuration space (Firecracker) */
static int present = -1;                /* -1: not looked yet */

void pci_disable(void)
{
    present = 0;
}

int pci_present(void)
{
    if (present < 0)
        present = pci_cfg_present();
    return present;
}

static void fill(struct pci_dev *out, int bus, int dev, int fn, uint32_t id);

/* vfio-pci.ids=: devices kept from the kernel's drivers, for the device
   gate (dev/vfio.c); the finders below never return them */
#define NRESERVE 8
#define ANY 0xFFFFFFFFu
/* vfio-pci.ids= entries, as Linux's vfio-pci takes them: each field
   ANY (ffffffff) for any; class compared under its mask */
static struct { uint32_t vendor, device, subvendor, subdevice, class, mask; } reserved_ids[NRESERVE];
static int nreserved;

/* up to 8 hex digits; how many */
static int hex(const char *s, uint32_t *v)
{
    uint32_t x = 0;
    int i = 0;
    for (; i < 8; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            break;
        x = x * 16 + (uint32_t)d;
    }
    *v = x;
    return i;
}

/* "VENDOR:DEVICE[:SUBVENDOR[:SUBDEVICE[:CLASS[:CLASS_MASK]]]][,...]", hex;
   ffffffff for any (e.g. ffffffff:ffffffff:ffffffff:ffffffff:0c0330:ffffff,
   every xHCI controller); -1: not understood */
int pci_reserve_ids(const char *s)
{
    while (*s) {
        if (nreserved == NRESERVE)
            return -1;
        uint32_t f[6] = { ANY, ANY, ANY, ANY, 0, 0 };
        int k = 0;
        for (; k < 6; k++) {
            int n = hex(s, &f[k]);
            if (n == 0)
                return -1;
            s += n;
            if (*s != ':')
                break;
            s++;
        }
        if (k < 1 || k == 6)
            return -1;
        if (f[0] != ANY)
            f[0] &= 0xFFFF;
        if (f[1] != ANY)
            f[1] &= 0xFFFF;
        reserved_ids[nreserved].vendor = f[0];
        reserved_ids[nreserved].device = f[1];
        reserved_ids[nreserved].subvendor = f[2];
        reserved_ids[nreserved].subdevice = f[3];
        reserved_ids[nreserved].class = f[4];
        reserved_ids[nreserved].mask = f[5];
        nreserved++;
        if (*s == ',')
            s++;
        else if (*s)
            return -1;
    }
    return 0;
}

static int field_is(uint32_t want, uint32_t have) { return want == ANY || want == have; }

static int reserved(int bus, int dev, int fn, uint32_t id)
{
    for (int i = 0; i < nreserved; i++) {
        if (!field_is(reserved_ids[i].vendor, id & 0xFFFF) || !field_is(reserved_ids[i].device, id >> 16))
            continue;
        uint32_t sub = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x2C);
        uint32_t cls = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x08) >> 8;
        if (field_is(reserved_ids[i].subvendor, sub & 0xFFFF) && field_is(reserved_ids[i].subdevice, sub >> 16)
            && ((cls ^ reserved_ids[i].class) & reserved_ids[i].mask) == 0)
            return 1;
    }
    return 0;
}

/* the nth device reserved for the gate, in bus order */
int pci_find_reserved(int nth, struct pci_dev *out)
{
    if (!pci_present() || !nreserved)
        return -1;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;
                    continue;
                }
                if (reserved(bus, dev, fn, id) && nth-- == 0) {
                    fill(out, bus, dev, fn, id);
                    return 0;
                }
            }
    return -1;
}

/* the nth (from 0) function there is, any kind, in bus order (a device
   whose header says it has one function: only that one, since some
   answer at every function number) */
int pci_nth(int nth, struct pci_dev *out)
{
    if (!pci_present())
        return -1;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;
                    continue;
                }
                if (nth-- == 0) {
                    fill(out, bus, dev, fn, id);
                    return 0;
                }
                if (fn == 0 && !(pci_cfg_read32((uint8_t)bus, (uint8_t)dev, 0, 0x0C) & 0x800000u))
                    break;              /* (header type bit 7 clear: a single function) */
            }
    return -1;
}

/* which driver took a device: the kernel's (pci_claim), or the gate's */
#define NCLAIM 64
static struct { uint8_t bus, dev, fn; const char *driver; } claims[NCLAIM];
static int nclaims;

void pci_claim(const struct pci_dev *d, const char *driver)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].bus == d->bus && claims[i].dev == d->dev && claims[i].fn == d->fn) {
            claims[i].driver = driver;
            return;
        }
    if (nclaims < NCLAIM) {
        claims[nclaims].bus = d->bus;
        claims[nclaims].dev = d->dev;
        claims[nclaims].fn = d->fn;
        claims[nclaims++].driver = driver;
    }
}

const char *pci_driver(const struct pci_dev *d)
{
    for (int i = 0; i < nclaims; i++)
        if (claims[i].bus == d->bus && claims[i].dev == d->dev && claims[i].fn == d->fn)
            return claims[i].driver;
    if (reserved(d->bus, d->dev, d->fn, (uint32_t)d->vendor | (uint32_t)d->device << 16))
        return "vfio-pci";
    return 0;
}

int pci_find(uint16_t vendor, uint16_t device, struct pci_dev *out)
{
    return pci_find_nth(vendor, device, 0, out);
}

static void fill(struct pci_dev *out, int bus, int dev, int fn, uint32_t id)
{
    out->bus = (uint8_t)bus;
    out->dev = (uint8_t)dev;
    out->fn = (uint8_t)fn;
    out->vendor = (uint16_t)id;
    out->device = (uint16_t)(id >> 16);
    out->irq = (uint8_t)(cfg(out, 0x3C) & 0xFF);
}

/* the nth (from 0) device of a class (0x010601: SATA, AHCI), in bus order */
int pci_find_class(uint32_t class_code, int nth, struct pci_dev *out)
{
    if (!pci_present())
        return -1;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;
                    continue;
                }
                uint32_t cls = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x08) >> 8;
                if (cls == class_code && !reserved(bus, dev, fn, id) && nth-- == 0) {
                    fill(out, bus, dev, fn, id);
                    return 0;
                }
            }
    return -1;
}

/* the nth (from 0) such device, in bus order */
int pci_find_nth(uint16_t vendor, uint16_t device, int nth, struct pci_dev *out)
{
    if (!pci_present())
        return -1;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;          /* no device: no functions */
                    continue;
                }
                if ((id & 0xFFFF) == vendor && (id >> 16) == device && !reserved(bus, dev, fn, id) && nth-- == 0) {
                    fill(out, bus, dev, fn, id);
                    return 0;
                }
            }
    return -1;
}

void pci_enable_mem_and_dma(const struct pci_dev *d)
{
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF0000u) | (cmd & 0xFFFF) | 0x06);   /* memory space, bus master */
}

int pci_cap(const struct pci_dev *d, uint8_t id)
{
    if (!(pci_read32(d, 0x04) >> 16 & 0x10))   /* (status: no capability list) */
        return 0;
    int off = pci_read32(d, 0x34) & 0xFC;
    for (int n = 0; off && n < 48; n++) {
        uint32_t v = pci_read32(d, (uint8_t)off);
        if ((v & 0xFF) == id)
            return off;
        off = (v >> 8) & 0xFC;
    }
    return 0;
}

/* its interrupt: a message (MSI, to the boot CPU) when it can send one, as
   that needs no routing tables; else its legacy line */
int pci_irq(const struct pci_dev *d, void (*fn)(void))
{
    int cap = pci_cap(d, 0x05);
    int vec = cap ? msi_alloc(fn) : -1;
    if (vec < 0) {
        uint32_t cmd = pci_read32(d, 0x04);
        if (cmd & (1u << 10))           /* its line turned off (by the firmware's driver): on */
            pci_write32(d, 0x04, (cmd & 0xFFFF) & ~(1u << 10));
        uint32_t gsi;
        uint8_t pin = (uint8_t)(cfg(d, 0x3C) >> 8);
        if (acpi_pci_gsi(d->bus, d->dev, pin, &gsi) == 0 && irq_register_pci(gsi, fn, 0, 0) == 0)
            return 0;                   /* (ACPI's routing: the line register means the PICs) */
        irq_register(d->irq, fn);
        return 0;
    }
    uint32_t ctl = pci_read32(d, (uint8_t)cap);
    int is64 = (ctl >> 16) & 0x80;
    uint64_t ma;
    uint32_t md;
    pci_msi_message(d, vec, &ma, &md);
    pci_write32(d, (uint8_t)(cap + 4), (uint32_t)ma);
    if (is64) {
        pci_write32(d, (uint8_t)(cap + 8), (uint32_t)(ma >> 32));
        pci_write32(d, (uint8_t)(cap + 12), md);
    } else {
        pci_write32(d, (uint8_t)(cap + 8), md);
    }
    /* enabled, one message (bits 6:4 = 0) */
    pci_write32(d, (uint8_t)cap, (ctl & ~(0x70u << 16)) | (1u << 16));
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF) | (1u << 10));       /* its line: off */
    return 1;
}

/* MSI-X: entry 0 of its table, to this CPU; every source the device
   points at entry 0 then raises fn. 1: on; 0: it has no MSI-X (or no
   vector is left) and nothing changed. */
int pci_msix(const struct pci_dev *d, void (*fn)(void))
{
    int cap = pci_cap(d, 0x11);
    if (!cap)
        return 0;
    uint32_t tbl = pci_read32(d, (uint8_t)(cap + 4));
    uint64_t base = pci_bar_addr(d, tbl & 7);
    if (!base)
        return 0;
    volatile uint8_t *entry = ioremap(base + (tbl & ~7u), 16);
    if (!entry)
        return 0;
    int vec = msi_alloc(fn);
    if (vec < 0)
        return 0;
    uint32_t ctl = pci_read32(d, (uint8_t)cap);
    pci_write32(d, (uint8_t)cap, ctl | (1u << 30));          /* enabled, all masked meanwhile */
    uint64_t ma;
    uint32_t md;
    pci_msi_message(d, vec, &ma, &md);
    writel((uint32_t)ma, entry);
    writel((uint32_t)(ma >> 32), entry + 4);
    writel(md, entry + 8);
    writel(0, entry + 12);                                  /* unmasked */
    pci_write32(d, (uint8_t)cap, (ctl | (1u << 31)) & ~(1u << 30));
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF) | (1u << 10));       /* its line: off */
    return 1;
}

/* a memory BAR's address, 64-bit ones whole; 0 for I/O space or none */
uint64_t pci_bar_addr(const struct pci_dev *d, int n)
{
    uint32_t bar = pci_bar(d, n);
    if (bar & 1)
        return 0;
    uint64_t a = bar & ~0xFu;
    if ((bar & 6) == 4 && n < 5)
        a |= (uint64_t)pci_bar(d, n + 1) << 32;
    return a;
}

void pci_enable_io_and_dma(const struct pci_dev *d)
{
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF0000u) | (cmd & 0xFFFF) | 0x05);   /* I/O space, bus master */
}

uint32_t pci_bar(const struct pci_dev *d, int n)
{
    return pci_read32(d, (uint8_t)(0x10 + 4 * n));
}

/* a BAR's size (its address bits that hold a written 1 stay 0), with its
   decoding off meanwhile; 0: none. 64-bit BARs whole. */
uint64_t pci_bar_size(const struct pci_dev *d, int n)
{
    uint8_t off = (uint8_t)(0x10 + 4 * n);
    uint32_t cmd = pci_read32(d, 0x04);
    pci_write32(d, 0x04, (cmd & 0xFFFF) & ~3u);
    uint32_t old = pci_read32(d, off);
    pci_write32(d, off, 0xFFFFFFFFu);
    uint32_t lo = pci_read32(d, off);
    pci_write32(d, off, old);
    uint64_t size = 0;
    if (old & 1) {                      /* I/O space: 16 address bits */
        if (lo & ~3u)
            size = (~(uint64_t)(lo & ~3u) + 1) & 0xFFFF;
    } else if ((old & 6) == 4 && n < 5) {   /* 64-bit memory */
        uint8_t hi_off = (uint8_t)(off + 4);
        uint32_t oldhi = pci_read32(d, hi_off);
        pci_write32(d, hi_off, 0xFFFFFFFFu);
        uint64_t mask = (uint64_t)pci_read32(d, hi_off) << 32 | (lo & ~0xFu);
        pci_write32(d, hi_off, oldhi);
        if (mask)
            size = ~mask + 1;
    } else if (lo & ~0xFu) {            /* 32-bit memory */
        size = (~(uint64_t)(lo & ~0xFu) + 1) & 0xFFFFFFFFu;
    }
    pci_write32(d, 0x04, cmd & 0xFFFF);
    return size;
}

/* function-level reset, if its PCI Express capability offers one; the
   caller waits 100 ms before touching it again. 0: started. */
int pci_flr(const struct pci_dev *d)
{
    int cap = pci_cap(d, 0x10);
    if (!cap || !(pci_read32(d, (uint8_t)(cap + 4)) & (1u << 28)))
        return -1;
    uint32_t ctl = pci_read32(d, (uint8_t)(cap + 8));
    pci_write32(d, (uint8_t)(cap + 8), (ctl & 0xFFFF) | (1u << 15));
    return 0;
}

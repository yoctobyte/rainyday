/* Gibux x86-64: PCI configuration space (mechanism #1, ports 0xCF8/0xCFC). */
#include "../../dev/pci.h"
#include "asm/io.h"
#include "irq.h"
#include "apic.h"
#include "../../mm.h"

static uint32_t addr(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    return 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) |
           ((uint32_t)fn << 8) | (off & 0xFC);
}

static uint32_t cfg_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    outl(0xCF8, addr(bus, dev, fn, off));
    return inl(0xCFC);
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off)
{
    return cfg_read(d->bus, d->dev, d->fn, off);
}

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    outl(0xCF8, addr(d->bus, d->dev, d->fn, off));
    outl(0xCFC, v);
}

/* is there a PCI bus, by mechanism #1? Its address port keeps what is
   written to it; a machine without one (Firecracker) answers 0 to
   everything. pci=off on the command line says no too. */
static int present = -1;                /* -1: not looked yet */

void pci_disable(void)
{
    present = 0;
}

int pci_present(void)
{
    if (present < 0) {
        uint32_t old = inl(0xCF8);
        outl(0xCF8, 0x80000000u);
        present = inl(0xCF8) == 0x80000000u;
        outl(0xCF8, old);
    }
    return present;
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
    out->irq = (uint8_t)(cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x3C) & 0xFF);
}

/* the nth (from 0) device of a class (0x010601: SATA, AHCI), in bus order */
int pci_find_class(uint32_t class_code, int nth, struct pci_dev *out)
{
    if (!pci_present())
        return -1;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;
                    continue;
                }
                uint32_t cls = cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x08) >> 8;
                if (cls == class_code && nth-- == 0) {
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
                uint32_t id = cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;          /* no device: no functions */
                    continue;
                }
                if ((id & 0xFFFF) == vendor && (id >> 16) == device && nth-- == 0) {
                    out->bus = (uint8_t)bus;
                    out->dev = (uint8_t)dev;
                    out->fn = (uint8_t)fn;
                    out->vendor = vendor;
                    out->device = device;
                    out->irq = (uint8_t)(cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x3C) & 0xFF);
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

/* its interrupt: a message (MSI, to this CPU: the boot one) when it can send one, as
   that needs no routing tables; else its legacy line */
int pci_irq(const struct pci_dev *d, void (*fn)(void))
{
    int cap = pci_cap(d, 0x05);
    int vec = cap ? msi_alloc(fn) : -1;
    if (vec < 0) {
        uint32_t cmd = pci_read32(d, 0x04);
        if (cmd & (1u << 10))           /* its line turned off (by the firmware's driver): on */
            pci_write32(d, 0x04, (cmd & 0xFFFF) & ~(1u << 10));
        irq_register(d->irq, fn);
        return 0;
    }
    uint32_t ctl = pci_read32(d, (uint8_t)cap);
    int is64 = (ctl >> 16) & 0x80;
    pci_write32(d, (uint8_t)(cap + 4), 0xFEE00000u | apic_id() << 12);
    if (is64) {
        pci_write32(d, (uint8_t)(cap + 8), 0);
        pci_write32(d, (uint8_t)(cap + 12), (uint32_t)vec);     /* fixed, edge */
    } else {
        pci_write32(d, (uint8_t)(cap + 8), (uint32_t)vec);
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
    volatile uint32_t *entry = ioremap(base + (tbl & ~7u), 16);
    if (!entry)
        return 0;
    int vec = msi_alloc(fn);
    if (vec < 0)
        return 0;
    uint32_t ctl = pci_read32(d, (uint8_t)cap);
    pci_write32(d, (uint8_t)cap, ctl | (1u << 30));          /* enabled, all masked meanwhile */
    entry[0] = 0xFEE00000u | apic_id() << 12;
    entry[1] = 0;
    entry[2] = (uint32_t)vec;                               /* fixed, edge */
    entry[3] = 0;                                           /* unmasked */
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

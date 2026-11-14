/* Gibux: PCI devices: finding them, their capabilities, BARs and
   interrupts. The arch provides configuration-space access and the MSI
   message (asm/pci.h). */
#include <stdint.h>
#include "pci.h"
#include "asm/pci.h"
#include "asm/irq.h"
#include "asm/io.h"
#include "../mm.h"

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
                uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;          /* no device: no functions */
                    continue;
                }
                if ((id & 0xFFFF) == vendor && (id >> 16) == device && nth-- == 0) {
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
        irq_register(d->irq, fn);
        return 0;
    }
    uint32_t ctl = pci_read32(d, (uint8_t)cap);
    int is64 = (ctl >> 16) & 0x80;
    uint64_t ma;
    uint32_t md;
    pci_msi_message(vec, &ma, &md);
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
    pci_msi_message(vec, &ma, &md);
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

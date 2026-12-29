/* Rainyday x86-64: PCI configuration space (mechanism #1, ports 0xCF8/0xCFC;
   the extended space past 256 bytes through the ACPI MCFG table's memory
   window, ECAM) and MSI messages (to a local APIC). */
#include <stdint.h>
#include "asm/pci.h"
#include "asm/io.h"
#include "apic.h"
#include "../../dev/pci.h"
#include "../../dev/iommu.h"
#include "../../mm.h"

static uint32_t addr(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    return 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) |
           ((uint32_t)fn << 8) | (off & 0xFC);
}

uint32_t pci_cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    outl(0xCF8, addr(bus, dev, fn, off));
    return inl(0xCFC);
}

void pci_cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v)
{
    outl(0xCF8, addr(bus, dev, fn, off));
    outl(0xCFC, v);
}

/* ECAM: segment 0's window from the MCFG table, each bus's 1 MiB mapped
   when first used (below 4 GiB the direct map has it already) */
struct mcfg_entry {
    uint64_t base;
    uint16_t segment;
    uint8_t start, end;
    uint32_t reserved;
} __attribute__((packed));

static int ecam_looked;
static uint64_t ecam_base;
static uint8_t ecam_start, ecam_end;
static volatile uint8_t *ecam_bus[256];

static volatile uint8_t *ecam(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    if (!ecam_looked) {
        ecam_looked = 1;
        const uint8_t *t = acpi_find_table("MCFG", 0);
        uint32_t len = t ? *(const uint32_t *)(t + 4) : 0;
        for (uint32_t o = 44; t && o + sizeof(struct mcfg_entry) <= len; o += sizeof(struct mcfg_entry)) {
            const struct mcfg_entry *e = (const struct mcfg_entry *)(t + o);
            if (e->segment == 0 && e->start <= e->end && e->base) {
                ecam_base = e->base;
                ecam_start = e->start;
                ecam_end = e->end;
                break;
            }
        }
    }
    if (!ecam_base || bus < ecam_start || bus > ecam_end || dev > 31 || fn > 7 || off > 4092)
        return 0;
    if (!ecam_bus[bus])
        ecam_bus[bus] = ioremap(ecam_base + ((uint64_t)bus << 20), 1 << 20);
    return ecam_bus[bus] ? ecam_bus[bus] + ((uint32_t)dev << 15 | (uint32_t)fn << 12 | (off & ~3u)) : 0;
}

/* the extended space (off up to 4095): all ones where there is none */
uint32_t pci_cfg_read_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    if (off < 256)
        return pci_cfg_read32(bus, dev, fn, (uint8_t)off);
    volatile uint8_t *a = ecam(bus, dev, fn, off);
    return a ? readl(a) : 0xFFFFFFFFu;
}

void pci_cfg_write_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v)
{
    if (off < 256) {
        pci_cfg_write32(bus, dev, fn, (uint8_t)off, v);
        return;
    }
    volatile uint8_t *a = ecam(bus, dev, fn, off);
    if (a)
        writel(v, a);
}

/* The address port keeps what is written to it; a machine without one
   (Firecracker) answers 0 to everything. */
int pci_cfg_present(void)
{
    uint32_t old = inl(0xCF8);
    outl(0xCF8, 0x80000000u);
    int r = inl(0xCF8) == 0x80000000u;
    outl(0xCF8, old);
    return r;
}

void pci_line_set(const struct pci_dev *d) { (void)d; }  /* (ACPI routes the pin: acpi_pci_gsi) */

/* to the boot CPU's local APIC: fixed delivery, edge; through the IOMMU's
   interrupt remapping when it is on */
void pci_msi_message(const struct pci_dev *d, int vec, uint64_t *address, uint32_t *data)
{
    if (d && iommu_irq_msi(vec, d->bus << 8 | d->dev << 3 | d->fn, address, data) == 0)
        return;
    *address = 0xFEE00000u | apic_id() << 12;
    *data = (uint32_t)vec;
}

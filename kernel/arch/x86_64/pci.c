/* Rainyday x86-64: PCI configuration space (mechanism #1, ports 0xCF8/0xCFC)
   and MSI messages (to a local APIC). */
#include <stdint.h>
#include "asm/pci.h"
#include "asm/io.h"
#include "apic.h"
#include "../../dev/pci.h"
#include "../../dev/iommu.h"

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

/* to the boot CPU's local APIC: fixed delivery, edge; through the IOMMU's
   interrupt remapping when it is on */
void pci_msi_message(const struct pci_dev *d, int vec, uint64_t *address, uint32_t *data)
{
    if (d && iommu_irq_msi(vec, d->bus << 8 | d->dev << 3 | d->fn, address, data) == 0)
        return;
    *address = 0xFEE00000u | apic_id() << 12;
    *data = (uint32_t)vec;
}

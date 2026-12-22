/* Rainyday: a PCI host bridge with ECAM, as the device tree tells of it
   ("pci-host-ecam-generic": QEMU's virt): configuration space in memory. */
#include <stdint.h>
#include "asm/io.h"
#include "../../mm.h"
#include "../../lib/fdt.h"
#include "common.h"

static uint64_t ecam_pa;
static volatile uint8_t *ecam_bus[256]; /* each bus's 1 MiB, mapped when first used */

static volatile uint8_t *ecam(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    if (!ecam_bus[bus])
        ecam_bus[bus] = ioremap(ecam_pa + ((uint64_t)bus << 20), 1u << 20);
    return ecam_bus[bus] ? ecam_bus[bus] + ((uint32_t)dev << 15 | (uint32_t)fn << 12 | (off & 0xFFC)) : 0;
}

uint32_t pci_host_read(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off)
{
    volatile uint8_t *r = ecam(bus, dev, fn, off);
    return r ? readl(r) : 0xFFFFFFFFu;
}

void pci_host_write(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v)
{
    volatile uint8_t *r = ecam(bus, dev, fn, off);
    if (r)
        writel(v, r);
}

int pci_host(int *bus_max)
{
    uint64_t size;
    int node = fdt_find(0, "pci-host-ecam-generic");
    if (node < 0 || fdt_reg(node, 0, &ecam_pa, &size) < 0 || size < 1u << 20)
        return -1;
    *bus_max = size >> 20 > 256 ? 255 : (int)(size >> 20) - 1;
    return node;
}

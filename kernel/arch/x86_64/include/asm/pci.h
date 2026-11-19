/* Rainyday x86-64: what the portable PCI code (dev/pci.c) needs from the
   arch (arch/x86_64/pci.c). */
#ifndef RAINYDAY_ASM_PCI_H
#define RAINYDAY_ASM_PCI_H

#include <stdint.h>

int pci_cfg_present(void);              /* 1: configuration space answers */
uint32_t pci_cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void pci_cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v);
/* the extended space too (off < 4096; past 256 only with ECAM: all ones
   read, writes dropped, without it) */
uint32_t pci_cfg_read_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off);
void pci_cfg_write_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v);
struct pci_dev;
/* the MSI (and MSI-X) message from device d that raises vector vec, as
   msi_alloc gave it (d 0: from no PCI device, never remapped: the IOMMU's
   own fault events) */
void pci_msi_message(const struct pci_dev *d, int vec, uint64_t *address, uint32_t *data);

#endif

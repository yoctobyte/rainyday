/* Gibux x86-64: what the portable PCI code (dev/pci.c) needs from the
   arch (arch/x86_64/pci.c). */
#ifndef GIBUX_ASM_PCI_H
#define GIBUX_ASM_PCI_H

#include <stdint.h>

int pci_cfg_present(void);              /* 1: configuration space answers */
uint32_t pci_cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void pci_cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v);
/* the MSI (and MSI-X) message that raises vector vec, as msi_alloc gave it */
void pci_msi_message(int vec, uint64_t *address, uint32_t *data);

#endif

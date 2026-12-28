/* Rainyday aarch64: what the portable PCI code (dev/pci.c) needs from the
   arch (arch/aarch64/pci.c). */
#ifndef RAINYDAY_ASM_PCI_H
#define RAINYDAY_ASM_PCI_H

#include <stdint.h>

int pci_cfg_present(void);              /* 1: configuration space answers (set up at the first call) */
uint32_t pci_cfg_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void pci_cfg_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v);
uint32_t pci_cfg_read_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off);
void pci_cfg_write_ext(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v);
#define PCI_LINES 255                    /* the line register: an interrupt as asm/irq.h has it (arch/common/pci.c) */
struct pci_dev;
/* the MSI (and MSI-X) message that raises interrupt vec, as msi_alloc gave it */
void pci_msi_message(const struct pci_dev *d, int vec, uint64_t *address, uint32_t *data);

#endif

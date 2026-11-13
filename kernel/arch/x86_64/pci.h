/* Gibux x86-64: PCI configuration space through the legacy ports. */
#ifndef GIBUX_ARCH_X86_64_PCI_H
#define GIBUX_ARCH_X86_64_PCI_H

#include <stdint.h>

struct pci_dev {
    uint8_t bus, dev, fn;
    uint16_t vendor, device;
    uint8_t irq;                /* the legacy interrupt line (PIC) */
};

uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
int pci_find(uint16_t vendor, uint16_t device, struct pci_dev *out);
int pci_find_nth(uint16_t vendor, uint16_t device, int nth, struct pci_dev *out);
void pci_enable_io_and_dma(const struct pci_dev *d);
uint32_t pci_bar(const struct pci_dev *d, int n);
void irq_unmask(int irq);

#endif

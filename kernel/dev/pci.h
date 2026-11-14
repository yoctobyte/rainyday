/* Gibux: PCI devices (the x86-64 implementation, through the legacy
   configuration ports, is arch/x86_64/pci.c). */
#ifndef GIBUX_DEV_PCI_H
#define GIBUX_DEV_PCI_H

#include <stdint.h>

struct pci_dev {
    uint8_t bus, dev, fn;
    uint16_t vendor, device;
    uint8_t irq;                /* the legacy interrupt line (PIC) */
};

int pci_present(void);                    /* 0: no PCI bus (or pci=off) */
void pci_disable(void);
uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
int pci_find(uint16_t vendor, uint16_t device, struct pci_dev *out);
int pci_find_nth(uint16_t vendor, uint16_t device, int nth, struct pci_dev *out);
int pci_find_class(uint32_t class_code, int nth, struct pci_dev *out);   /* class, subclass, interface */
void pci_enable_io_and_dma(const struct pci_dev *d);
void pci_enable_mem_and_dma(const struct pci_dev *d);
int pci_cap(const struct pci_dev *d, uint8_t id);   /* a capability's offset; 0: none */
int pci_irq(const struct pci_dev *d, void (*fn)(void));   /* MSI if it can, else its line; 1: MSI */
uint32_t pci_bar(const struct pci_dev *d, int n);
uint64_t pci_bar_addr(const struct pci_dev *d, int n);   /* a memory BAR, 64-bit ones whole; 0: I/O or none */
int pci_msix(const struct pci_dev *d, void (*fn)(void));   /* MSI-X entry 0 to fn; 1: on */

#endif

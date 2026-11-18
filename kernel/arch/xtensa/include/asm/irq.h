/* Rainyday Xtensa: interrupts for drivers (irq.c). A "line" is an
   ESP32-S3 peripheral interrupt source, routed by the interrupt matrix to
   a CPU interrupt; MSI and GSIs are PCI's and answer -1 here. */
#ifndef RAINYDAY_ASM_IRQ_H
#define RAINYDAY_ASM_IRQ_H

#include <stdint.h>

void irq_register(int irq, void (*fn)(void));   /* a legacy line, and unmask it */
int msi_alloc(void (*fn)(void));                 /* a vector of its own; -1: none left */
int msi_alloc_arg(void (*fn)(void *), void *arg); /* the same, its handler given arg */
void msi_free(int vec);                          /* (msi_alloc_arg's) */
int irq_register_arg(int irq, void (*fn)(void *), void *arg);   /* a legacy line, shared; -1: full */
void irq_unregister_arg(int irq, void (*fn)(void *), void *arg);
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci);   /* any GSI, a vector of its own; -1: cannot */
void irq_unmask(int irq);
/* a PCI device's line by the GSI ACPI routes it to: shared, level, active
   low (below 16: the ISA line); fn or fn_arg(arg); -1: cannot */
int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg);
void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg);

#endif

/* Gibux x86-64: interrupts for drivers (irq.c). */
#ifndef GIBUX_ASM_IRQ_H
#define GIBUX_ASM_IRQ_H

#include <stdint.h>

void irq_register(int irq, void (*fn)(void));   /* a legacy line, and unmask it */
int msi_alloc(void (*fn)(void));                 /* a vector of its own; -1: none left */
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci);   /* any GSI, a vector of its own; -1: cannot */
void irq_unmask(int irq);

#endif

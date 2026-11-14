/* Gibux x86-64: the legacy interrupt controllers (8259 PICs), the 8254 timer
   and the CMOS clock. */
#ifndef GIBUX_ARCH_X86_64_IRQ_H
#define GIBUX_ARCH_X86_64_IRQ_H

#include <stdint.h>

void irq_init(void);            /* PICs remapped to 32..47, timer at HZ, serial IRQ */
void irq_handle(int irq, int from_user);
uint64_t rtc_epoch(void);
void rtc_get(int t[6]);                 /* year, month, day, hour, minute, second */
void rtc_set(const int t[6]);
int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d);
void irq_register(int irq, void (*fn)(void));   /* and unmask it */
int msi_alloc(void (*fn)(void));                 /* a vector of its own; -1: none left */
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci);   /* any GSI, a vector of its own; -1: cannot */
void msi_handle(int n);
void irq_unmask(int irq);       /* seconds since 1970 from the CMOS clock */

#endif

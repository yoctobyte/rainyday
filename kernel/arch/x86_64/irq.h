/* Gibux x86-64: the legacy interrupt controllers (8259 PICs), the 8254 timer
   and the CMOS clock. */
#ifndef GIBUX_ARCH_X86_64_IRQ_H
#define GIBUX_ARCH_X86_64_IRQ_H

#include <stdint.h>

void irq_init(void);            /* PICs remapped to 32..47, timer at HZ, serial IRQ */
void irq_handle(int irq, int from_user);
uint64_t rtc_epoch(void);
void irq_register(int irq, void (*fn)(void));   /* and unmask it */
void irq_unmask(int irq);       /* seconds since 1970 from the CMOS clock */

#endif

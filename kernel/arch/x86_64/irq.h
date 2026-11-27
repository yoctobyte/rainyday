/* Rainyday x86-64: the legacy interrupt controllers (8259 PICs), the 8254 timer
   and the CMOS clock. */
#ifndef RAINYDAY_ARCH_X86_64_IRQ_H
#define RAINYDAY_ARCH_X86_64_IRQ_H

#include <stdint.h>
#include "asm/irq.h"
#include "asm/rtc.h"

void irq_init(void);            /* PICs remapped to 32..47, timer at HZ, serial IRQ */
void pic_resume(void);          /* after S3: the PICs programmed again */
void irq_handle(int irq, int from_user);
void msi_handle(int n);

#endif

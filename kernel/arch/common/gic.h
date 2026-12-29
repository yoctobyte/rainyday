/* Rainyday: ARM's interrupt controller (gic.c), for the 64- and 32-bit ARM
   arches' own files. */
#ifndef RAINYDAY_ARCH_GIC_H
#define RAINYDAY_ARCH_GIC_H

int gic_init(void);                     /* the interrupt controller the device tree names; -1: none known */
void gic_cpu_init(void);                /* another CPU's part of it */
int gic_suspend(void);                  /* hibernation: its state kept, all of it off; -1: it cannot be */
void gic_wake(const int *irq, int n);   /* after it: these alone on, to wake the machine */
void gic_resume(void);                  /* as it was, from nothing (on the boot CPU) */
void gic_handle(int user);              /* the interrupts pending, each to its handler */
void irq_percpu(int irq, void (*fn)(int user));    /* a private interrupt's (PPI's) handler, one for all CPUs */
void irq_percpu_on(int irq);            /* enabled on this CPU */
void irq_percpu_active(int irq, int on);        /* (GICv3) as if being handled here: does not come; or not */

#endif

/* Rainyday: hibernation on the arches of arch/common/common.h: between
   hibernate.c here and the arch's (included by its asm/hib.h, which has
   struct hib_cpu, and in it ctx, what suspend_save keeps). */
#ifndef RAINYDAY_ARCH_COMMON_HIBERNATE_H
#define RAINYDAY_ARCH_COMMON_HIBERNATE_H

#include <stdint.h>

/* the arch's: */
int suspend_save(struct hib_ctx *c);     /* 0; and again, by suspend_jump: 1 */
void suspend_jump(struct hib_ctx *c) __attribute__((noreturn));
void hib_cpu_keep(struct hib_cpu *c);           /* this CPU's, but ctx */
void hib_cpu_set(const struct hib_cpu *c);      /* this CPU, as boot.S leaves it: as at boot, and as kept */
void hib_cpu_start(void);               /* one of the others, just started: as at boot, its interrupts too */
void hib_cpu_off(void);                 /* this CPU (returns: it could not) */
int hib_cpu_is_off(int cpu);
long hib_cpu_on(int cpu);               /* at secondary_start, with secondary_stack; 0, or the firmware's error */
int hib_firmware(void);                 /* it can do these, and turn the machine off */
void hib_power_off(void);               /* (returns: it could not) */
int hib_irqs_suspend(void);             /* the interrupt controller's state kept, all of it off; -1: it cannot be */
void hib_irqs_resume(void);             /* as it was, from nothing (on CPU 0) */
#ifdef ARCH_SUSPEND
int hib_can_suspend(void);              /* the firmware can suspend to RAM */
long hib_suspend(void);                 /* so do, and wake at secondary_start on secondary_stack, as CPU 0 (returns: its error) */
void hib_irqs_wake(int irq);            /* after hib_irqs_suspend: this one on, to wake the machine; -1: none */
#endif

#ifdef ARCH_HIB_PCI_RESUMED
void hib_pci_resumed(void);             /* PCI's configuration is back, the drivers are still asleep */
#else
static inline void hib_pci_resumed(void) { }
#endif

/* hibernate.c's, for arch_hib_go: */
void hib_quiet(void);                   /* the devices, the other CPUs and the interrupts off */
uint64_t hib_stack(int cpu);            /* the top of a stack to come back on */
void hib_wake(void) __attribute__((noreturn));  /* the image's CPU 0, on hib_stack(0) by its own tables */

#endif

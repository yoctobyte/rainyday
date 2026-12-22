/* Rainyday aarch64: system registers and barriers, for this directory. */
#ifndef RAINYDAY_ARCH_AARCH64_ARM64_H
#define RAINYDAY_ARCH_AARCH64_ARM64_H

#include <stdint.h>

#define read_sysreg(r) ({ uint64_t v_; __asm__ volatile ("mrs %0, " #r : "=r"(v_)); v_; })
#define write_sysreg(v, r) ({ uint64_t v_ = (v); __asm__ volatile ("msr " #r ", %0" : : "r"(v_) : "memory"); })

static inline void isb(void) { __asm__ volatile ("isb" : : : "memory"); }
static inline void dsb_ish(void) { __asm__ volatile ("dsb ish" : : : "memory"); }
static inline void dsb_ishst(void) { __asm__ volatile ("dsb ishst" : : : "memory"); }
static inline void dsb_sy(void) { __asm__ volatile ("dsb sy" : : : "memory"); }

/* the 4-bit field of an ID register at bit b */
#define ID_FIELD(r, b) ((read_sysreg(r) >> (b)) & 0xF)

extern int cpu_has_pan;                 /* cpu.c */

/* gic.c */
int gic_init(void);                     /* the interrupt controller the device tree names; -1: none known */
void gic_cpu_init(void);                /* another CPU's part of it */
void gic_handle(int user);              /* the interrupts pending, each to its handler */
void gic_send_ipi(int cpu, int sgi);
void irq_percpu(int irq, void (*fn)(int user));    /* a private interrupt's (PPI's) handler, one for all CPUs */
void irq_percpu_on(int irq);            /* enabled on this CPU */
int fdt_irq(int node, int i, int *level);       /* the i-th interrupt of a device tree node as an INTID, or -1 */
/* the message by which device dev (as the controller knows it) raises
   msi_alloc's interrupt; 0, or an error */
int gic_msi_message(uint32_t dev, int irq, uint64_t *address, uint32_t *data);
#define SGI_RESCHED 0
#define SGI_FLUSH   1
#define SGI_STOP    2

/* its.c: message interrupts of a GICv3 */
#define LPI_FIRST 8192
#define NLPI      64
int its_init(volatile uint8_t *redist, uint64_t redist_pa);
int its_map(uint32_t dev, int lpi, uint64_t *address, uint32_t *data);
void its_unmap(int lpi);

/* timer.c */
void timer_cpu_init(void);              /* this CPU's timer, ticking */

/* dtb.c */
extern uint64_t boot_dtb;               /* the device tree, physical (boot.S) */
int dtb_init(void);                     /* read its header (again is fine); 0, -1 none */

/* setup.c */
long psci(uint32_t fn, uint64_t a, uint64_t b, uint64_t c);    /* -1 (not supported) without PSCI */
#define PSCI_CPU_ON     0xC4000003u
#define PSCI_SYSTEM_OFF 0x84000008u
#define PSCI_SYSTEM_RESET 0x84000009u

/* vm.c */
void vm_leave_idmap(void);              /* a CPU off boot.S's tables, once */
void vm_map_ram(void);                  /* boot.mmap's RAM into the direct map (before pmm_init) */

#endif

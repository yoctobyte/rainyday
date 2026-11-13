/* Gibux x86-64: the ACPI tables the kernel reads (acpi.c) and the local and
   I/O APICs (apic.c). Without an ACPI MADT the legacy PICs stay (irq.c). */
#ifndef GIBUX_ARCH_X86_64_APIC_H
#define GIBUX_ARCH_X86_64_APIC_H

#include <stdint.h>

#define MAXCPU 16

/* vectors: 32..47 the 16 ISA/PCI interrupt lines (32: the timer), then
   the CPUs' messages to each other, and the spurious vector */
#define VEC_IRQ0      32
#define VEC_FLUSH     48                /* reload CR3: page tables changed */
#define VEC_RESCHED   49                /* something became runnable */
#define VEC_STOP      50                /* panic: stop */
#define VEC_SPURIOUS  63
#define VEC_MSI0      64                /* PCI devices' MSI: 64 .. 64 + NMSI - 1 */
#define NMSI          16

struct acpi_info {
    int ncpu;                           /* enabled processors in the MADT */
    uint8_t apic_id[MAXCPU];            /* their local APIC ids (the first: the boot CPU's) */
    uint64_t lapic_phys;
    uint64_t ioapic_phys;               /* 0: none */
    uint32_t ioapic_gsi;                /* the first interrupt it serves */
    /* ISA interrupt overrides: line i is GSI gsi[i], with MPS flags */
    uint32_t gsi[16];
    uint16_t flags[16];
};

extern struct acpi_info acpi;
int acpi_init(void);                    /* 0: a MADT was found */

int apic_init(void);                    /* the boot CPU's APICs; 0: in use (PICs off) */
int apic_active(void);
void apic_ap_init(void);                /* another CPU's local APIC, its timer */
void apic_eoi(void);
void apic_unmask(int irq);              /* route ISA/PCI line irq to the boot CPU */
uint32_t apic_id(void);                 /* this CPU's */
void apic_send_ipi(uint32_t apic_id, int vector);
void apic_send_ipi_others(int vector);
int apic_start_cpu(uint32_t apic_id, uint32_t trampoline_phys);  /* INIT, SIPI, SIPI */

#endif

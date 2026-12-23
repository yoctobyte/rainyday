/* Rainyday x86-64: the ACPI tables the kernel reads (acpi.c) and the local and
   I/O APICs (apic.c). Without an ACPI MADT the legacy PICs stay (irq.c). */
#ifndef RAINYDAY_ARCH_X86_64_APIC_H
#define RAINYDAY_ARCH_X86_64_APIC_H

#include <stdint.h>
#include "asm/smp.h"


/* vectors: 32..47 the 16 ISA/PCI interrupt lines (32: the timer), then
   the CPUs' messages to each other, and the spurious vector */
#define VEC_IRQ0      32
#define VEC_FLUSH     48                /* reload CR3: page tables changed */
#define VEC_RESCHED   49                /* something became runnable */
#define VEC_STOP      50                /* panic: stop */
#define VEC_SPURIOUS  63
#define VEC_MSI0      64                /* PCI devices' MSI: 64 .. 64 + NMSI - 1 */
#define NMSI          64                /* (entry.S has a stub for each)*/

#define ACPI_MAX_TABLES 64

struct acpi_info {
    int ncpu;                           /* enabled processors in the MADT */
    uint8_t apic_id[MAXCPU];            /* their local APIC ids (the first: the boot CPU's) */
    uint64_t lapic_phys;
    int nioapic;                        /* I/O APICs (a microVM has two) */
    uint64_t ioapic_phys[4];            /* (the first: the ISA lines') */
    uint32_t ioapic_gsi[4];             /* the first interrupt each serves */
    uint8_t ioapic_id[4];               /* their ids (the IOMMU's DMAR names them by these) */
    /* ISA interrupt overrides: line i is GSI gsi[i], with MPS flags */
    uint32_t gsi[16];
    uint16_t flags[16];
    /* the FADT: power off and restart */
    uint16_t pm1a_cnt, pm1b_cnt;        /* PM1 control ports (0: none) */
    uint16_t smi_cmd;                   /* where ACPI mode is asked for, and with what */
    uint8_t acpi_enable;
    int s5;                             /* \_S5 found in the DSDT: its sleep types */
    uint16_t slp_typa, slp_typb;
    int reset_io;                       /* a reset register in I/O space */
    uint16_t reset_port;
    uint8_t reset_value;
    uint64_t reset_mem;                 /* ... or in memory */
    int reset_pci;                      /* ... or in bus 0's configuration space: */
    uint8_t reset_dev, reset_fn, reset_off;
    /* hardware-reduced ACPI (no PM1 blocks: cloud-hypervisor): the sleep
       control register, in I/O space or memory */
    int sleep_io;
    uint64_t sleep_ctl;
    uint8_t day_alrm, mon_alrm;         /* the clock's alarm day and month: CMOS registers (0: none) */
    const void *dmar;                   /* the DMAR table (Intel VT-d), or 0 */
    /* for the AML unit: the tables, and the FADT's fixed hardware */
    int ntables;
    const void *tables[ACPI_MAX_TABLES];        /* (in the RSDT's order) */
    const void *fadt, *dsdt;
    void *facs;                         /* (its global lock) */
    uint16_t sci_irq;                   /* the SCI: an ISA line (9 mostly) */
    uint8_t acpi_disable;
    uint16_t pm1a_evt, pm1b_evt;        /* PM1 event blocks: status, then enable */
    uint8_t pm1_evt_len;
    uint16_t gpe0_blk, gpe1_blk;        /* general-purpose event blocks */
    uint8_t gpe0_len, gpe1_len, gpe1_base;
    uint32_t fadt_flags;
};

extern struct acpi_info acpi;
int acpi_init(void);                    /* 0: a MADT was found */
const void *acpi_find_table(const char sig[4], int nth);   /* the nth with that signature; 0: none */
void acpi_poweroff(void);               /* returns if it could not */
struct sdt;
const struct sdt *acpi_table_at(uint64_t pa);    /* a table where the kernel can read it, or 0 */
int acpi_suspend_s3(uint32_t vec, uint8_t typa, uint8_t typb);   /* -1: it did not sleep */
void acpi_restart(void);                /* returns if it could not */
int acpi_reboot_param(const char *v);   /* reboot=acpi|kbd|pci|triple: tried first */

int apic_init(void);                    /* the boot CPU's APICs; 0: in use (PICs off) */
int apic_active(void);
void apic_ap_init(void);                /* another CPU's local APIC, its timer */
void apic_suspend(void);                /* S3: the I/O APICs' entries kept */
void apic_resume(void);                 /* and put back, the local APIC ticking again */
void apic_eoi(void);
void apic_unmask(int irq);              /* route ISA/PCI line irq to the boot CPU */
int apic_route_gsi(uint32_t gsi, int vec, int pci);
void apic_remap_ioapics(void);           /* (interrupt remapping came on: the entries set so far) */  /* any GSI to vector vec (edge, high; pci: level, low); -1: none */
uint32_t apic_id(void);                 /* this CPU's */
void apic_send_ipi(uint32_t apic_id, int vector);
void apic_send_ipi_others(int vector);
void apic_send_nmi_others(void);        /* (it reaches a CPU with interrupts off) */
int apic_start_cpu(uint32_t apic_id, uint32_t trampoline_phys);  /* INIT, SIPI, SIPI */

#endif

/* Rainyday: the ACPI namespace in the kernel (the AML unit: kernel/acpi, and
   the arch's use of it: arch/x86_64/acpi_aml.c).
   Without the unit the kernel reads the tables only (arch acpi.c): PCI
   interrupts take the line the firmware wrote, \_S5 is found by its
   pattern, and there is no power button. */
#ifndef RAINYDAY_ACPI_ACPI_H
#define RAINYDAY_ACPI_ACPI_H

#include <stdint.h>
#include "config.h"

#ifdef CONFIG_AML
/* the DSDT and SSDTs loaded, devices initialised, the interrupt model
   given (_PIC), the SCI on (power button, general-purpose events) */
void acpi_aml_init(void);
void acpi_aml_disable(void);            /* acpi=noaml on the command line */
/* a PCI device's interrupt pin (1-4, as configuration space has it) as a
   GSI, through the bridges' _PRT; 0, or -1: not routed by ACPI */
int acpi_pci_gsi(uint8_t bus, uint8_t dev, uint8_t pin, uint32_t *gsi);
/* before entering sleep state (5: soft off): _PTS; and its SLP_TYP values */
int acpi_aml_sleep(int state, uint8_t *slp_typa, uint8_t *slp_typb);
int acpi_aml_has_sleep(int state);       /* \_Sx is there (no _PTS run) */
void acpi_aml_suspend(void);             /* S3: the event enables kept */
void acpi_aml_resume(int state);         /* back: ACPI mode, the enables, _WAK */
#else
static inline void acpi_aml_init(void) {}
static inline void acpi_aml_disable(void) {}
static inline int acpi_pci_gsi(uint8_t bus, uint8_t dev, uint8_t pin, uint32_t *gsi)
{ (void)bus; (void)dev; (void)pin; (void)gsi; return -1; }
static inline int acpi_aml_sleep(int state, uint8_t *a, uint8_t *b)
{ (void)state; (void)a; (void)b; return -1; }
static inline int acpi_aml_has_sleep(int state) { (void)state; return 0; }
static inline void acpi_aml_suspend(void) {}
static inline void acpi_aml_resume(int state) { (void)state; }
#endif

#endif

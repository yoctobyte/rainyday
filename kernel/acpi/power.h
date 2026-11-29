/* Rainyday: a laptop's batteries, AC adapter and lid through ACPI
   (arch/x86_64/acpi_power.c), and the sysfs files that show them
   (fs/sysfs.c: /sys/class/power_supply). */
#ifndef RAINYDAY_ACPI_POWER_H
#define RAINYDAY_ACPI_POWER_H

#include <stddef.h>
#include <stdint.h>
#include "config.h"

#ifdef CONFIG_AML
#include "aml.h"
void acpi_power_init(void);             /* found in the namespace; the lid's input device */
int acpi_power_notify(aml_node *n, uint64_t value);    /* 1: one of these, handled */
int acpi_power_count(void);
const char *acpi_power_name(int i);     /* "BAT0", "AC" */
int acpi_power_battery(int i);          /* 1: a battery, 0: the adapter */
long acpi_power_attrs(int i, char *buf, size_t n);     /* "name=value" lines, asked now */
#else
static inline int acpi_power_count(void) { return 0; }
static inline const char *acpi_power_name(int i) { (void)i; return 0; }
static inline int acpi_power_battery(int i) { (void)i; return 0; }
static inline long acpi_power_attrs(int i, char *buf, size_t n) { (void)i; (void)buf; (void)n; return 0; }
#endif
void sysfs_power_changed(int i);        /* (sysfs.c) its change uevent */

#endif

/* Rainyday: what the kernel asks of the ACPI namespace, once the tables are
   loaded (portable: kernel/acpi/acpi_ns.c). */
#ifndef RAINYDAY_ACPI_NS_H
#define RAINYDAY_ACPI_NS_H

#include <stdint.h>
#include "aml.h"

/* _REG for the spaces always there, then \_SB._INI and each device's _INI
   (as its _STA allows), parents before children (ACPI 6.5 §6.5.1) */
void acpi_ns_init_devices(void);
/* \_PIC: 0 the PICs, 1 the I/O APICs (what _PRT then answers for) */
void acpi_ns_set_pic(int mode);

/* a PCI interrupt pin's route, from the _PRT of each bridge that has one */
struct acpi_prt {
    uint16_t seg;
    uint8_t bus, dev, pin;              /* pin: 0-3 for INTA-INTD */
    uint32_t gsi;
    uint8_t level, low;                 /* level-triggered; active low */
};
int acpi_ns_pci_routes(struct acpi_prt **out);         /* how many (the table stays) */
/* the route for one pin of a device on bus; -1: no _PRT names it */
int acpi_ns_pci_route(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t pin, struct acpi_prt *out);

/* \_Sx's two sleep type values (5: soft off) */
int acpi_ns_sleep_type(int state, uint8_t *a, uint8_t *b);
/* run \_PTS(state) (and \_GTS where there) before going to sleep */
void acpi_ns_prepare_sleep(int state);

/* the embedded controller (ec.c): found (PNP0C09), its space handler on,
   _REG(EmbeddedControl) run; -1: none. Its GPE (-1: none), and what to
   run when that fires (the _Qxx of each waiting query). */
int acpi_ec_init(void);
int acpi_ec_gpe(void);
void acpi_ec_query(void);

/* PCI hotplug (hotplug.c): a slot's device check, bus check or eject request
   noted (1; 0: not one of these, or too many), and done, outside any method */
int acpi_hotplug_notify(aml_node *n, uint64_t value);
void acpi_hotplug_work(void);

/* resource templates (_CRS): the index-th interrupt in it */
int acpi_res_irq(aml_obj *crs, int index, uint32_t *irq, uint8_t *level, uint8_t *low);

#endif

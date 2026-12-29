/* Rainyday: PCI hotplug as ACPI tells it (tickets 0067, 0167): a slot's Notify
   (ACPI 6.5 §5.6.6), sent by the method of a general-purpose event (a PC) or
   of the Generic Event Device (hardware-reduced ACPI: aarch64, riscv64).
   Which slot it is, by the namespace; what comes and goes is
   dev/hotplug.c's. */
#include <stdint.h>
#include "acpi.h"
#include "acpi_ns.h"
#include "aml.h"
#include "../dev/pci.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "asm/pci.h"

/* n's own object name (not one found further up), an integer */
static int own_int(aml_node *n, const char *name, uint64_t *v)
{
    aml_node *h = aml_find(n, name);
    aml_obj *o = 0;
    int ok = h && h->parent == n && aml_eval(h, 0, 0, &o) == 0 && o && o->type == AML_INTEGER;
    if (ok)
        *v = o->integer;
    aml_put(o);
    return ok ? 0 : -1;
}

/* n's own _HID or _CID says it is a PCI root bridge (PNP0A03, PCI Express's
   PNP0A08): as an EISA number (PCs) or a name (ARM's tables) */
static int root_id(aml_node *n, const char *what)
{
    aml_node *h = aml_find(n, what);
    aml_obj *o = 0;
    int yes = h && h->parent == n && aml_eval(h, 0, 0, &o) == 0 && o &&
              ((o->type == AML_INTEGER && ((uint32_t)o->integer == 0x030AD041 || (uint32_t)o->integer == 0x080AD041)) ||
               (o->type == AML_STRING && (strcmp(o->str.data, "PNP0A03") == 0 || strcmp(o->str.data, "PNP0A08") == 0)));
    aml_put(o);
    return yes;
}

/* a PCI root bridge's bus; -1: n is none */
static int root_bus(aml_node *n)
{
    uint64_t bbn = 0;
    if (!n || (!root_id(n, "_HID") && !root_id(n, "_CID")))
        return -1;
    own_int(n, "_BBN", &bbn);
    return (int)(bbn & 0xFF);
}

/* the bus the devices under node p are on: a root bridge's, or a
   PCI-to-PCI bridge's secondary (p a device with _ADR on its parent's) */
static int node_bus(aml_node *p, int depth)
{
    uint64_t adr;
    int bus = root_bus(p);
    if (bus >= 0 || !p || depth > 8 || own_int(p, "_ADR", &adr) < 0)
        return bus;
    int up = node_bus(p->parent, depth + 1);
    if (up < 0)
        return -1;
    uint8_t dev = (uint8_t)(adr >> 16 & 0x1F), fn = (uint8_t)(adr & 7);
    if ((pci_cfg_read32((uint8_t)up, dev, fn, 0) & 0xFFFF) == 0xFFFF ||
        (pci_cfg_read32((uint8_t)up, dev, fn, 0x0C) >> 16 & 0x7F) != 1)
        return -1;                      /* (not a PCI-to-PCI bridge there) */
    return (int)(pci_cfg_read32((uint8_t)up, dev, fn, 0x18) >> 8 & 0xFF);
}

/* a slot's Notify, done after the method that sent it (ACPICA's
   notify handlers run queued too): device check (1) or bus check (0),
   the functions new there added, those gone (surprise removal) taken
   away; eject request (3), each function let go (refused while a kernel
   driver or a gated device's owner has it), then _EJ0 */
#define NHOTPLUG 16
static struct { aml_node *n; uint8_t value; } hotplug_q[NHOTPLUG];
static int nhotplug;

static void slot_eject(aml_node *n, int bus, int dev)
{
    if (pci_hot_remove(bus, dev, 0) > 0) {
        aml_obj *one = aml_int(1), *r = 0;
        if (aml_eval_path(n, "_EJ0", &one, 1, &r) < 0)
            kprintf("pci: %02x:%02x: _EJ0 failed\n", bus, dev);
        aml_put(r);
        aml_put(one);
    }
}

void acpi_hotplug_work(void)
{
    for (int q = 0; q < nhotplug; q++) {
        aml_node *n = hotplug_q[q].n;
        uint64_t adr;
        int bus = node_bus(n->parent, 0);
        if (bus < 0 || own_int(n, "_ADR", &adr) < 0 || ((adr & 0xFFFF) != 0xFFFF && (adr & 0xFFFF) > 7)) {
            char path[64];
            aml_path(n, path, sizeof path);
            kprintf("acpi: Notify(%s, %#x): not a PCI slot\n", path, hotplug_q[q].value);
            continue;
        }
        int dev = (int)(adr >> 16 & 0x1F);
        if (hotplug_q[q].value == 3)
            slot_eject(n, bus, dev);
        else
            pci_hot_add(bus, dev);
    }
    nhotplug = 0;
}

int acpi_hotplug_notify(aml_node *n, uint64_t value)
{
    if (value > 1 && value != 3)
        return 0;
    for (int q = 0; q < nhotplug; q++)
        if (hotplug_q[q].n == n && hotplug_q[q].value == value)
            return 1;
    if (nhotplug == NHOTPLUG)
        return 0;
    hotplug_q[nhotplug].n = n;
    hotplug_q[nhotplug++].value = (uint8_t)value;
    return 1;
}

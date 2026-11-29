/* Rainyday x86-64: the ACPI namespace in the kernel (acpi/acpi.h): the tables
   loaded, PCI interrupt routing, and the events the SCI brings (ACPI 6.5
   §4.8 fixed hardware, §5.6 events). The SCI handler only notes what
   happened; the methods run later from the scheduler (defer_*), under the
   big lock, never in an interrupt. */
#include <stdint.h>
#include "../../acpi/acpi.h"
#include "../../acpi/acpi_ns.h"
#include "../../acpi/aml.h"
#include "../../acpi/power.h"
#include "../../kprintf.h"
#include "../../dev/rtc.h"
#include "../../proc.h"
#include "../../lib/string.h"
#include "../../dev/input.h"
#include "../../dev/pci.h"
#include "../../dev/vfio.h"
#include "../../fs.h"
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/pci.h"
#include "asm/atomic.h"
#include "apic.h"

#define PWRBTN (1u << 8)
#define KEY_POWER 116
#define BUS_HOST 0x19

static int loaded, disabled;

void acpi_aml_disable(void)
{
    disabled = 1;
}
static struct input_dev *button;
static int defer_bit = -1;

static volatile uint32_t pending_pm1;
static volatile uint32_t pending_gpe[8];        /* (256 events) */
static uint8_t gpe_edge[32];                    /* by _Exx: edge-triggered */
static uint8_t gpe_has[32];                     /* a method to run */
static uint32_t gpe_count[256];
static uint64_t gpe_since;

/* ------------------------------------------------------- the power button */

static void power_button(void)
{
    kprintf("acpi: the power button\n");
    if (button) {
        input_event(button, EV_KEY, KEY_POWER, 1);
        input_sync(button);
        input_event(button, EV_KEY, KEY_POWER, 0);
        input_sync(button);
    }
}

static int is_power_button(aml_node *n)
{
    aml_obj *o = 0;
    int yes = 0;
    if (aml_eval_path(n, "_HID", 0, 0, &o) == 0 && o) {
        aml_node *h = aml_find(n, "_HID");
        yes = h && h->parent == n &&
              ((o->type == AML_INTEGER && (uint32_t)o->integer == 0x0C0CD041) ||
               (o->type == AML_STRING && strcmp(o->str.data, "PNP0C0C") == 0));
    }
    aml_put(o);
    return yes;
}

/* ------------------------------------------------------------- hotplug */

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

/* a PCI root bridge (PNP0A03, PCI Express's PNP0A08): its bus */
static int root_bus(aml_node *n)
{
    uint64_t hid, bbn = 0;
    if (!n || own_int(n, "_HID", &hid) < 0)
        return -1;
    if ((uint32_t)hid != 0x030AD041 && (uint32_t)hid != 0x080AD041) {
        if (own_int(n, "_CID", &hid) < 0 || ((uint32_t)hid != 0x030AD041 && (uint32_t)hid != 0x080AD041))
            return -1;
    }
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

static void hotplug_work(void)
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

static void notify(aml_node *n, uint64_t value)
{
    char path[64];
    if (value == 0x80 && is_power_button(n)) {
        power_button();
        return;
    }
    if (acpi_power_notify(n, value))
        return;                         /* (a battery, the adapter, the lid) */
    if (value <= 1 || value == 3) {
        for (int q = 0; q < nhotplug; q++)
            if (hotplug_q[q].n == n && hotplug_q[q].value == value)
                return;
        if (nhotplug < NHOTPLUG) {
            hotplug_q[nhotplug].n = n;
            hotplug_q[nhotplug++].value = (uint8_t)value;
            return;
        }
    }
    aml_path(n, path, sizeof path);
    kprintf("acpi: Notify(%s, %#llx)\n", path, (unsigned long long)value);
}

static int find_button(aml_node *n, void *arg)
{
    if (n->obj && n->obj->type == AML_DEVICE && is_power_button(n) && (aml_sta(n) & 1)) {
        *(int *)arg = 1;
        return 1;
    }
    return 0;
}

/* --------------------------------------------------- the event registers */

static int gpe_port(int n, int enable, uint16_t *port, uint8_t *bit)
{
    /* GPE0: events 0 .. 4*len-1; GPE1: from its base */
    int half0 = acpi.gpe0_len / 2, half1 = acpi.gpe1_len / 2;
    if (acpi.gpe0_blk && n < 8 * half0) {
        *port = (uint16_t)(acpi.gpe0_blk + (enable ? half0 : 0) + n / 8);
    } else if (acpi.gpe1_blk && n >= acpi.gpe1_base && n - acpi.gpe1_base < 8 * half1) {
        int k = n - acpi.gpe1_base;
        *port = (uint16_t)(acpi.gpe1_blk + (enable ? half1 : 0) + k / 8);
    } else
        return -1;
    *bit = (uint8_t)(1u << (n % 8));
    return 0;
}

static void gpe_enable(int n, int on)
{
    uint16_t port;
    uint8_t bit;
    if (gpe_port(n, 1, &port, &bit) == 0)
        outb(port, (uint8_t)(on ? inb(port) | bit : inb(port) & ~bit));
}

static void gpe_clear(int n)
{
    uint16_t port;
    uint8_t bit;
    if (gpe_port(n, 0, &port, &bit) == 0)
        outb(port, bit);                /* (write 1 to clear) */
}

static int ngpe(void)
{
    int n = 4 * acpi.gpe0_len;
    if (acpi.gpe1_blk && acpi.gpe1_base + 4 * acpi.gpe1_len > n)
        n = acpi.gpe1_base + 4 * acpi.gpe1_len;
    return n > 256 ? 256 : n;
}

static uint16_t pm1_read(int enable)
{
    int half = acpi.pm1_evt_len / 2;
    uint16_t v = 0;
    if (acpi.pm1a_evt)
        v |= inw((uint16_t)(acpi.pm1a_evt + (enable ? half : 0)));
    if (acpi.pm1b_evt)
        v |= inw((uint16_t)(acpi.pm1b_evt + (enable ? half : 0)));
    return v;
}

static void pm1_write(int enable, uint16_t v)
{
    int half = acpi.pm1_evt_len / 2;
    if (acpi.pm1a_evt)
        outw((uint16_t)(acpi.pm1a_evt + (enable ? half : 0)), v);
    if (acpi.pm1b_evt)
        outw((uint16_t)(acpi.pm1b_evt + (enable ? half : 0)), v);
}

/* the SCI: note, clear or mask, and leave the rest to acpi_work */
static void sci(void)
{
    uint16_t sts = pm1_read(0), en = pm1_read(1);
    if (sts & en & PWRBTN) {
        pm1_write(0, PWRBTN);
        pending_pm1 = PWRBTN;
    }
    int n = ngpe();
    for (int g = 0; g < n; g += 8) {
        uint16_t sp, ep;
        uint8_t b;
        if (gpe_port(g, 0, &sp, &b) < 0 || gpe_port(g, 1, &ep, &b) < 0)
            continue;
        uint8_t fired = (uint8_t)(inb(sp) & inb(ep));
        if (!fired)
            continue;
        outb(ep, (uint8_t)(inb(ep) & ~fired));      /* masked until its method has run */
        for (int k = 0; k < 8; k++)
            if (fired >> k & 1) {
                if (gpe_edge[(g + k) / 8] >> k & 1)
                    gpe_clear(g + k);
            {
                volatile uint32_t *w = &pending_gpe[(g + k) / 32];
                uint32_t v;
                do
                    v = *w;
                while (cmpxchg32(w, v, v | 1u << ((g + k) % 32)) != v);
            }
            }
    }
    if (defer_bit >= 0)
        defer_raise(defer_bit);
}

static void run_gpe(int n)
{
    if (n == acpi_ec_gpe()) {           /* the embedded controller's: its queries */
        acpi_ec_query();
        gpe_enable(n, 1);
        return;
    }
    char name[12] = "\\_GPE._L00";
    int edge = gpe_edge[n / 8] >> (n % 8) & 1;
    name[7] = edge ? 'E' : 'L';
    name[8] = "0123456789ABCDEF"[n >> 4 & 15];
    name[9] = "0123456789ABCDEF"[n & 15];
    aml_obj *r = 0;
    aml_eval_path(0, name, 0, 0, &r);
    aml_put(r);
    if (!edge)
        gpe_clear(n);
    /* a GPE that will not stop (a level its method does not clear) stays off */
    uint64_t now = ticks;
    if (now - gpe_since > HZ) {
        gpe_since = now;
        memset(gpe_count, 0, sizeof gpe_count);
    }
    if (++gpe_count[n] > 200) {
        kprintf("acpi: GPE %#x fires without end: left off\n", n);
        return;
    }
    gpe_enable(n, 1);
}

static void ged_work(void);
static void ged_init(void);

static void acpi_work(void)
{
    ged_work();
    uint32_t pm1 = pending_pm1;
    pending_pm1 = 0;
    if (pm1 & PWRBTN)
        power_button();
    for (int w = 0; w < 8; w++) {
        uint32_t bits;
        do
            bits = pending_gpe[w];
        while (cmpxchg32(&pending_gpe[w], bits, 0) != bits);
        for (int k = 0; bits; k++, bits >>= 1)
            if (bits & 1)
                run_gpe(32 * w + k);
    }
    hotplug_work();
}

/* the GPEs that have a method (\_GPE._Lxx or _Exx): cleared, then on */
static void gpe_setup(void)
{
    aml_node *gpe = aml_find(0, "\\_GPE");
    int on = 0;
    for (aml_node *c = gpe ? gpe->child : 0; c; c = c->next) {
        char nm[5];
        memcpy(nm, &c->name, 4);
        nm[4] = 0;
        int hi = nm[2] >= 'A' ? nm[2] - 'A' + 10 : nm[2] - '0';
        int lo = nm[3] >= 'A' ? nm[3] - 'A' + 10 : nm[3] - '0';
        if (nm[0] != '_' || (nm[1] != 'L' && nm[1] != 'E') || hi < 0 || hi > 15 || lo < 0 || lo > 15)
            continue;
        int n = hi * 16 + lo;
        if (n >= ngpe())
            continue;
        if (nm[1] == 'E')
            gpe_edge[n / 8] = (uint8_t)(gpe_edge[n / 8] | 1u << (n % 8));
        gpe_has[n / 8] = (uint8_t)(gpe_has[n / 8] | 1u << (n % 8));
        gpe_clear(n);
        gpe_enable(n, 1);
        on++;
    }
    int e = acpi_ec_gpe();
    if (e >= 0 && e < ngpe()) {
        gpe_edge[e / 8] = (uint8_t)(gpe_edge[e / 8] | 1u << (e % 8));     /* (its status cleared first) */
        gpe_clear(e);
        gpe_enable(e, 1);
        on++;
    }
    if (on)
        kprintf("acpi: %d general-purpose events on\n", on);
}

static void events_init(void)
{
    if (!acpi.pm1a_evt || !acpi.sci_irq) {
        defer_bit = defer_register(acpi_work);
        ged_init();                     /* (hardware-reduced: events through a GED) */
        return;
    }
    /* into ACPI mode (SCI_EN), from the firmware's SMI handling */
    if (acpi.pm1a_cnt && !(inw(acpi.pm1a_cnt) & 1) && acpi.smi_cmd && acpi.acpi_enable) {
        outb(acpi.smi_cmd, acpi.acpi_enable);
        for (int i = 0; i < 1000000 && !(inw(acpi.pm1a_cnt) & 1); i++)
            __asm__ volatile ("pause");
    }
    pm1_write(1, 0);                    /* every fixed event off, every status clear */
    pm1_write(0, 0xFFFF);
    int nbutton = 0;
    if (!(acpi.fadt_flags & (1u << 4))) {       /* PWR_BUTTON clear: the fixed power button */
        nbutton = 1;
        pm1_write(1, PWRBTN);
    } else
        aml_walk(0, find_button, &nbutton);
    if (nbutton && (button = input_new("Power Button", BUS_HOST, 0, 1))) {
        input_set(button, EV_KEY, KEY_POWER);
        if (input_register(button) < 0)
            button = 0;
    }
    defer_bit = defer_register(acpi_work);
    gpe_setup();
    irq_register(acpi.sci_irq, sci);
}

/* ------------------------------------------- the generic event device */

/* hardware-reduced ACPI (no PM1 or GPE blocks: cloud-hypervisor, arm64):
   a Generic Event Device (ACPI0013) lists interrupts in its _CRS; each
   runs its _EVT with the interrupt's number */
#define NGED 8
static struct { aml_node *dev; uint32_t gsi; } geds[NGED];
static int nged;
static volatile uint32_t pending_ged;

static void ged_fire(void *arg)
{
    int k = (int)(uintptr_t)arg;
    uint32_t v;
    do
        v = pending_ged;
    while (cmpxchg32(&pending_ged, v, v | 1u << k) != v);
    if (defer_bit >= 0)
        defer_raise(defer_bit);
}

static void ged_work(void)
{
    uint32_t bits;
    do
        bits = pending_ged;
    while (cmpxchg32(&pending_ged, bits, 0) != bits);
    for (int k = 0; bits; k++, bits >>= 1)
        if (bits & 1) {
            aml_obj *arg = aml_int(geds[k].gsi), *r = 0;
            if (arg)
                aml_eval_path(geds[k].dev, "_EVT", &arg, 1, &r);
            aml_put(r);
            aml_put(arg);
        }
}

static int find_ged(aml_node *n, void *arg)
{
    (void)arg;
    aml_obj *o = 0;
    aml_node *h = aml_find(n, "_HID");
    if (!n->obj || n->obj->type != AML_DEVICE || !h || h->parent != n ||
        aml_eval(h, 0, 0, &o) < 0 || !o) {
        aml_put(o);
        return 0;
    }
    int yes = o->type == AML_STRING && strcmp(o->str.data, "ACPI0013") == 0;
    aml_put(o);
    if (!yes || !(aml_sta(n) & 1))
        return 0;
    aml_obj *crs = 0;
    if (aml_eval_path(n, "_CRS", 0, 0, &crs) == 0)
        for (int i = 0; nged < NGED; i++) {
            uint32_t gsi;
            uint8_t level, low;
            if (acpi_res_irq(crs, i, &gsi, &level, &low) < 0)
                break;
            geds[nged].dev = n;
            geds[nged].gsi = gsi;
            int vec = msi_alloc_arg(ged_fire, (void *)(uintptr_t)nged);
            if (vec < 0 || apic_route_gsi(gsi, vec, level) < 0) {
                kprintf("acpi: cannot route the event device's GSI %u\n", gsi);
                continue;
            }
            nged++;
        }
    aml_put(crs);
    return 0;
}

static void ged_init(void)
{
    aml_walk(0, find_ged, 0);
    if (!nged)
        return;
    int nbutton = 0;
    aml_walk(0, find_button, &nbutton);
    if (nbutton && !button && (button = input_new("Power Button", BUS_HOST, 0, 1))) {
        input_set(button, EV_KEY, KEY_POWER);
        if (input_register(button) < 0)
            button = 0;
    }
    kprintf("acpi: %d event device interrupts\n", nged);
}

/* -------------------------------------------------------------- tables */

void acpi_aml_init(void)
{
    if (!acpi.dsdt || disabled)
        return;
    aml_init();
    aml_load_table(acpi.dsdt, 0);
    for (int i = 0;; i++) {
        const void *t = acpi_find_table("SSDT", i);
        if (!t)
            break;
        aml_load_table(t, 0);
    }
    aml_set_notify(notify);
    acpi_ns_init_devices();
    acpi_ns_set_pic(apic_active() ? 1 : 0);
    acpi_power_init();
    struct acpi_prt *r;
    int nr = acpi_ns_pci_routes(&r);
    kprintf("acpi: %u tables, %u objects, %u methods; %d PCI interrupt routes%s\n",
            aml_stats.tables, aml_stats.nodes, aml_stats.methods, nr,
            aml_stats.errors ? " (with errors, above)" : "");
    loaded = 1;
    events_init();
}

/* ------------------------------------------------------------- routing */

/* the PCI-to-PCI bridges (found once): which bus each leads to */
#define NBRIDGE 64
static struct { uint8_t bus, dev, fn, secondary; } bridges[NBRIDGE];
static int nbridges = -1;

static void find_bridges(void)
{
    nbridges = 0;
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) {
                    if (fn == 0)
                        break;
                    continue;
                }
                uint32_t hdr = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x0C) >> 16;
                if ((hdr & 0x7F) == 1 && nbridges < NBRIDGE) {
                    uint32_t b = pci_cfg_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x18);
                    bridges[nbridges].bus = (uint8_t)bus;
                    bridges[nbridges].dev = (uint8_t)dev;
                    bridges[nbridges].fn = (uint8_t)fn;
                    bridges[nbridges++].secondary = (uint8_t)(b >> 8);
                }
                if (fn == 0 && !(hdr & 0x80))
                    break;              /* (one function) */
            }
}

int acpi_pci_gsi(uint8_t bus, uint8_t dev, uint8_t pin, uint32_t *gsi)
{
    if (!loaded || pin < 1 || pin > 4)
        return -1;
    uint8_t p = (uint8_t)(pin - 1);
    for (int hops = 0; hops < 8; hops++) {
        struct acpi_prt r;
        if (acpi_ns_pci_route(0, bus, dev, p, &r) == 0) {
            *gsi = r.gsi;
            return 0;
        }
        /* no _PRT for this bus: the bridge above it, with the pin turned
           by the device number (the PCI-to-PCI bridge specification's swizzle) */
        if (nbridges < 0)
            find_bridges();
        int k = 0;
        while (k < nbridges && bridges[k].secondary != bus)
            k++;
        if (k == nbridges && bus != 0) {
            find_bridges();             /* (a bridge hot-added since: looked for again) */
            for (k = 0; k < nbridges && bridges[k].secondary != bus; k++)
                ;
        }
        if (k == nbridges || bus == 0)
            return -1;
        p = (uint8_t)((p + dev) % 4);
        bus = bridges[k].bus;
        dev = bridges[k].dev;
    }
    return -1;
}

int acpi_aml_has_sleep(int state)
{
    uint8_t a, b;
    return loaded && acpi_ns_sleep_type(state, &a, &b) == 0;
}

/* S3: the GPE and fixed-event enables kept, as the reset clears them; back
   from it, ACPI mode again if the firmware left the machine in legacy mode,
   every status cleared, the enables as they were, then \_WAK */
static uint8_t gpe_en_kept[32];
static uint16_t pm1_en_kept;

void acpi_aml_suspend(void)
{
    if (!acpi.pm1a_evt)
        return;
    pm1_en_kept = pm1_read(1);
    if (rtc_wake_armed()) {             /* the clock's alarm wakes it (RTC_EN; its status cleared first) */
        pm1_write(0, 1u << 10);
        pm1_write(1, pm1_en_kept | 1u << 10);
    }
    for (int g = 0; g < ngpe() && g < 256; g += 8) {
        uint16_t ep;
        uint8_t bit;
        if (gpe_port(g, 1, &ep, &bit) == 0)
            gpe_en_kept[g / 8] = inb(ep);
    }
}

void acpi_aml_resume(int state)
{
    if (acpi.pm1a_evt) {
        if (acpi.pm1a_cnt && !(inw(acpi.pm1a_cnt) & 1) && acpi.smi_cmd && acpi.acpi_enable) {
            outb(acpi.smi_cmd, acpi.acpi_enable);
            for (int i = 0; i < 1000000 && !(inw(acpi.pm1a_cnt) & 1); i++)
                __asm__ volatile ("pause");
        }
        pm1_write(0, 0xFFFF);
        pm1_write(1, pm1_en_kept);
        for (int g = 0; g < ngpe() && g < 256; g += 8) {
            uint16_t sp, ep;
            uint8_t bit;
            if (gpe_port(g, 0, &sp, &bit) == 0 && gpe_port(g, 1, &ep, &bit) == 0) {
                outb(sp, 0xFF);
                outb(ep, gpe_en_kept[g / 8]);
            }
        }
    }
    if (!loaded)
        return;
    aml_obj *arg = aml_int((uint64_t)state), *r = 0;
    aml_node *n = aml_find(0, "\\_WAK");
    if (n && arg)
        aml_eval(n, &arg, 1, &r);
    aml_put(r);
    aml_put(arg);
}

int acpi_aml_sleep(int state, uint8_t *a, uint8_t *b)
{
    if (!loaded)
        return -1;
    acpi_ns_prepare_sleep(state);
    return acpi_ns_sleep_type(state, a, b);
}

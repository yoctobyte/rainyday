/* Rainyday, aarch64 and loongarch64: the ACPI namespace (acpi/acpi.h) without a
   device tree: the DSDT and the SSDTs run, and out of them what the static
   tables do not tell (efi_acpi.c made a tree of those): virtio devices in
   memory (LNRO0005), the PCI root's interrupt lines (_PRT) and its window
   to the I/O ports (_CRS). Then what the interpreter reaches the machine
   with (acpi/aml_os.h). Events come from the Generic Event Device (ACPI 6.5
   §5.6.9): the power button; hotplug by them, batteries and buttons on
   GPIO lines not yet. */
#include <stdint.h>
#include <stdarg.h>
#include "asm/io.h"
#include "asm/clock.h"
#include "asm/irq.h"
#include "asm/layout.h"
#include "../../acpi/acpi.h"
#include "../../acpi/acpi_ns.h"
#include "../../acpi/aml.h"
#include "../../acpi/aml_os.h"
#include "../../acpi/power.h"
#include "../../dev/input.h"
#include "../../dev/virtio.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../mm.h"
#include "../../proc.h"
#include "asm/cpu.h"
#include "common.h"

static int loaded, disabled;
static uint64_t xsdt;
int acpi_s5_type = -1;                  /* what turns the machine off (\_S5) */
#define LINE(gsi) ((int)(gsi) - ACPI_GSI_BASE)  /* asm/layout.h: how ACPI counts the lines asm/irq.h has */

void acpi_aml_disable(void)
{
    disabled = 1;
}

/* ---- the tables ---- */

static uint64_t le(const uint8_t *p, int n)
{
    uint64_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

/* RAM, the firmware's part too: all of it is in the direct map */
static int is_ram(uint64_t pa, uint64_t len)
{
    uint64_t a, s;
    int n = fdt_path("/memory");
    for (int i = 0; fdt_reg(n, i, &a, &s) == 0; i++)
        if (pa >= a && pa - a < s && len <= s - (pa - a))
            return a + s <= DIRECT_MAP_SIZE;
    return 0;
}

const void *aml_os_map_table(uint64_t addr)
{
    if (!is_ram(addr, 36))
        return 0;
    const uint8_t *t = P2V(addr);
    uint64_t len = le(t + 4, 4);
    return len >= 36 && is_ram(addr, len) ? t : 0;
}

/* the i-th table with this signature */
static const uint8_t *table(const char *sig, int i)
{
    const uint8_t *x = xsdt ? aml_os_map_table(xsdt) : 0;
    for (uint32_t at = 36; x && at + 8 <= le(x + 4, 4); at += 8) {
        const uint8_t *t = aml_os_map_table(le(x + at, 8));
        if (t && memcmp(t, sig, 4) == 0 && i-- == 0)
            return t;
    }
    return 0;
}

static int id_is(const uint8_t *field, int n, const char *want)
{
    for (int i = 0; want && i < n && (want[i] || i); i++) {
        if (!want[i])
            return field[i] == 0 || field[i] == ' ';
        if (field[i] != (uint8_t)want[i])
            return 0;
    }
    return 1;
}

const void *aml_os_find_table(const char sig[4], const char *oem_id, const char *oem_table_id)
{
    for (int i = 0;; i++) {
        const uint8_t *t = table(sig, i);
        if (!t || (id_is(t + 10, 6, oem_id) && id_is(t + 16, 8, oem_table_id)))
            return t;
    }
}

/* ---- what the namespace tells ---- */

/* one of n's own _HID and _CID is this: a name, or as an EISA number */
static int is_a(aml_node *n, const char *name, uint32_t eisa)
{
    static const char *const ids[] = { "_HID", "_CID" };
    for (int i = 0; i < 2; i++) {
        aml_node *h = aml_find(n, ids[i]);
        aml_obj *o = 0;
        int yes = h && h->parent == n && aml_eval(h, 0, 0, &o) == 0 && o &&
                  ((o->type == AML_INTEGER && (uint32_t)o->integer == eisa) ||
                   (o->type == AML_STRING && strcmp(o->str.data, name) == 0));
        aml_put(o);
        if (yes)
            return 1;
    }
    return 0;
}

/* the first range of a kind (0 memory, 1 I/O ports) in resources; add: what
   makes the CPU's address of it */
static int range(aml_obj *crs, int kind, uint64_t *base, uint64_t *len, uint64_t *add)
{
    if (!crs || crs->type != AML_BUFFER)
        return -1;
    const uint8_t *b = crs->buf.data;
    uint32_t n;
    for (uint32_t i = 0; i < crs->buf.len; i += n) {
        n = b[i] & 0x80 ? i + 3 <= crs->buf.len ? 3 + (uint32_t)le(b + i + 1, 2) : 0 : 1u + (b[i] & 7);
        if (!n || n > crs->buf.len - i || b[i] >> 3 == 0x0F)
            break;                      /* (cut short, or the end tag) */
        const uint8_t *r = b + i;
        *add = 0;
        if (r[0] == 0x86 && kind == 0 && n >= 12) {     /* Memory32Fixed */
            *base = le(r + 4, 4);
            *len = le(r + 8, 4);
            return 0;
        }
        int w = r[0] == 0x88 ? 2 : r[0] == 0x87 ? 4 : r[0] == 0x8A ? 8 : 0;     /* (an address space, by its width) */
        if (w && n >= 6 + 5 * (uint32_t)w && r[3] == kind) {
            *base = le(r + 6 + w, w);
            *add = le(r + 6 + 3 * w, w);
            *len = le(r + 6 + 4 * w, w);
            return 0;
        }
    }
    return -1;
}

static int device(aml_node *n, void *arg)
{
    int *nvirtio = arg;
    if (!n->obj || n->obj->type != AML_DEVICE)
        return 0;
    int virtio = is_a(n, "LNRO0005", 0);
    if ((!virtio && !is_a(n, "PNP0A08", 0x080AD041) && !is_a(n, "PNP0A03", 0x030AD041)) || !(aml_sta(n) & 1))
        return 0;
    aml_obj *crs = 0;
    uint64_t base, len, add;
    uint32_t irq;
    uint8_t level, low;
    if (aml_eval_path(n, "_CRS", 0, 0, &crs) < 0)
        return 0;
    if (virtio) {
        if (range(crs, 0, &base, &len, &add) == 0 && acpi_res_irq(crs, 0, &irq, &level, &low) == 0) {
            virtio_mmio_add(base + add, len, (uint32_t)LINE(irq));
            ++*nvirtio;
        }
    } else {
        if (range(crs, 0, &base, &len, &add) == 0 && !add)
            pci_firmware_range(base, len);
        if (!pci_io && range(crs, 1, &base, &len, &add) == 0 && add && base + len <= 0x10000)
            pci_io = ioremap(add, base + len);
    }
    aml_put(crs);
    return 0;
}

/* the line of a pin (0-3) of a device on the root bus; -1: none told of */
int acpi_root_line(int dev, int pin)
{
    struct acpi_prt r;
    return loaded && acpi_ns_pci_route(0, 0, (uint8_t)dev, (uint8_t)pin, &r) == 0 && r.gsi >= ACPI_GSI_FIRST ? LINE(r.gsi) : -1;
}

/* ---- events ---- */

#define KEY_POWER 116
#define BUS_HOST 0x19
static struct input_dev *button;
static struct { aml_node *dev; uint32_t gsi; uint8_t level; volatile uint8_t came; } ged[8];
static int nged, event_bit = -1;

static void notify(aml_node *n, uint64_t value)
{
    if (value == 0x80 && is_a(n, "PNP0C0C", 0x0C0CD041)) {
        kprintf("acpi: the power button\n");
        for (int down = 1; button && down >= 0; down--) {
            input_event(button, EV_KEY, KEY_POWER, down);
            input_sync(button);
        }
        return;
    }
    char path[64];
    aml_path(n, path, sizeof path);
    kprintf("acpi: Notify(%s, %#llx)\n", path, (unsigned long long)value);
}

/* the interrupt: only noted; its method runs from the scheduler */
static void ged_irq(void *arg)
{
    int i = (int)(long)arg;
    if (ged[i].level)
        irq_mask(LINE(ged[i].gsi));      /* (it stays up until the method has looked) */
    ged[i].came = 1;
    defer_raise(event_bit);
}

static void ged_work(void)
{
    for (int i = 0; i < nged; i++) {
        if (!ged[i].came)
            continue;
        ged[i].came = 0;
        aml_obj *arg = aml_int(ged[i].gsi), *r = 0;
        if (arg)
            aml_eval_path(ged[i].dev, "_EVT", &arg, 1, &r);
        aml_put(r);
        aml_put(arg);
        if (ged[i].level)
            irq_unmask(LINE(ged[i].gsi));
    }
}

static int event_device(aml_node *n, void *arg)
{
    if (!n->obj || n->obj->type != AML_DEVICE || !(aml_sta(n) & 1))
        return 0;
    if (is_a(n, "PNP0C0C", 0x0C0CD041))
        *(int *)arg = 1;
    if (!is_a(n, "ACPI0013", 0))
        return 0;
    aml_obj *crs = 0;
    uint8_t low;
    aml_eval_path(n, "_CRS", 0, 0, &crs);
    for (int i = 0; nged < 8 && acpi_res_irq(crs, i, &ged[nged].gsi, &ged[nged].level, &low) == 0; i++) {
        ged[nged].dev = n;
        nged++;
    }
    aml_put(crs);
    return 0;
}

static void events_init(void)
{
    int has_button = 0;
    aml_walk(0, event_device, &has_button);
    aml_set_notify(notify);
    if (has_button && nged && (button = input_new("Power Button", BUS_HOST, 0, 1))) {
        input_set(button, EV_KEY, KEY_POWER);
        if (input_register(button) < 0)
            button = 0;
    }
    if (!nged || (event_bit = defer_register(ged_work)) < 0)
        return;
    for (int i = 0; i < nged; i++) {
        if (!ged[i].level)
            irq_edge(LINE(ged[i].gsi));
        irq_register_arg(LINE(ged[i].gsi), ged_irq, (void *)(long)i);
    }
}

void acpi_aml_init(void)
{
    int l, n = 0, tables = 1, bus_max;
    const void *p = fdt_prop(fdt_path("/chosen"), "rainyday,rsdp", &l);
    uint64_t rsdp = p && l == 8 ? fdt_cells(p, 2) : 0;
    if (disabled || !rsdp || !is_ram(rsdp, 36))
        return;
    xsdt = le((const uint8_t *)P2V(rsdp) + 24, 8);
    const uint8_t *fadt = table("FACP", 0);
    if (!fadt)
        return;
    uint64_t at = le(fadt + 4, 4) >= 148 ? le(fadt + 140, 8) : 0;
    const void *dsdt = aml_os_map_table(at ? at : le(fadt + 40, 4));
    pci_host(&bus_max);                 /* (methods may read the configuration space) */
    if (!dsdt || aml_init() < 0 || aml_load_table(dsdt, 0) < 0) {
        kprintf("acpi: the DSDT did not load\n");
        return;
    }
    for (const void *t; (t = table("SSDT", tables - 1)); tables++)
        aml_load_table(t, 0);
    acpi_ns_init_devices();
    loaded = 1;
    uint8_t a, b;
    if (acpi_ns_sleep_type(5, &a, &b) == 0)
        acpi_s5_type = a;
    aml_walk(0, device, &n);
    events_init();
    struct acpi_prt *r;
    kprintf("acpi: %d table%s; %d virtio devices, %d PCI interrupt routes, I/O ports %s, %d event interrupt(s)%s\n", tables, tables == 1 ? "" : "s",
            n, acpi_ns_pci_routes(&r), pci_io ? "reached" : "not reached", nged,
            button ? ", a power button" : "");
}

/* ---- what is not there ---- */

int acpi_pci_gsi(uint8_t bus, uint8_t dev, uint8_t pin, uint32_t *gsi)
{
    (void)bus; (void)dev; (void)pin; (void)gsi;
    return -1;                          /* (arch/common/pci.c wrote each function's line into it) */
}
int acpi_aml_sleep(int state, uint8_t *a, uint8_t *b) { (void)state; (void)a; (void)b; return -1; }
int acpi_aml_has_sleep(int state) { (void)state; return 0; }
void acpi_aml_suspend(void) {}
void acpi_aml_resume(int state) { (void)state; }
int acpi_power_count(void) { return 0; }
const char *acpi_power_name(int i) { (void)i; return 0; }
int acpi_power_battery(int i) { (void)i; return 0; }
long acpi_power_attrs(int i, char *buf, size_t n) { (void)i; (void)buf; (void)n; return 0; }

/* ---- the interpreter's machine ---- */

void *aml_os_alloc(size_t n)
{
    return kzalloc(n ? n : 1);
}

void aml_os_free(void *p)
{
    if (p)
        kfree(p);
}

void aml_os_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}

int aml_os_mem(int write, uint64_t addr, int width, uint64_t *v)
{
    static struct { uint64_t page; volatile uint8_t *va; } maps[16];    /* (devices' pages: few, kept) */
    int bytes = width / 8;
    if (addr + (uint64_t)bytes < addr)
        return -1;
    if (is_ram(addr, (uint64_t)bytes)) {
        if (write)
            memcpy(P2V(addr), v, (size_t)bytes);
        else
            *v = le(P2V(addr), bytes);
        return 0;
    }
    uint64_t page = addr & ~(uint64_t)(PAGE_SIZE - 1);
    if (addr & (uint64_t)(bytes - 1))
        return -1;                      /* (a device's registers: aligned) */
    volatile uint8_t *r = 0;
    for (int i = 0; i < 16 && !r; i++) {
        if (!maps[i].va) {
            maps[i].va = ioremap(page, PAGE_SIZE);
            maps[i].page = page;
        }
        if (maps[i].va && maps[i].page == page)
            r = maps[i].va + (addr - page);
    }
    if (!r)
        return -1;
    switch (width) {
    case 8:  if (write) writeb((uint8_t)*v, r); else *v = readb(r); return 0;
    case 16: if (write) writew((uint16_t)*v, r); else *v = readw(r); return 0;
    case 32: if (write) writel((uint32_t)*v, r); else *v = readl(r); return 0;
    case 64: if (write) writeq(*v, r); else *v = readq(r); return 0;
    }
    return -1;
}

int aml_os_io(int write, uint64_t port, int width, uint64_t *v)
{
    uint16_t p = (uint16_t)port;
    if (!pci_io || port + (uint64_t)width / 8 > 0x10000)
        return -1;
    switch (width) {
    case 8:  if (write) outb(p, (uint8_t)*v); else *v = inb(p); return 0;
    case 16: if (write) outw(p, (uint16_t)*v); else *v = inw(p); return 0;
    case 32: if (write) outl(p, (uint32_t)*v); else *v = inl(p); return 0;
    }
    return -1;
}

int aml_os_pci(int write, uint16_t seg, uint8_t bus, uint8_t dev, uint8_t fn, uint32_t off, int width, uint64_t *v)
{
    if (seg || dev > 31 || fn > 7 || width > 64 || off + (uint32_t)width / 8 > 4096)
        return -1;
    for (uint32_t i = 0; i < (uint32_t)width / 8; ) {       /* (a word at a time, part of it kept) */
        uint32_t at = off + i, shift = at % 4 * 8, w = pci_host_read(bus, dev, fn, (uint16_t)(at & ~3u));
        uint32_t n = 4 - at % 4 < (uint32_t)width / 8 - i ? 4 - at % 4 : (uint32_t)width / 8 - i;
        uint32_t mask = (n == 4 ? 0xFFFFFFFFu : (1u << 8 * n) - 1) << shift;
        if (write)
            pci_host_write(bus, dev, fn, (uint16_t)(at & ~3u), (w & ~mask) | ((uint32_t)(*v >> 8 * i) << shift & mask));
        else
            *v = (i ? *v : 0) | (uint64_t)((w & mask) >> shift) << 8 * i;
        i += n;
    }
    return 0;
}

void aml_os_stall_us(uint64_t us)
{
    for (uint64_t end = clock_ns() + us * 1000; clock_ns() < end; )
        cpu_relax();
}

void aml_os_sleep_ms(uint64_t ms)
{
    aml_os_stall_us(ms * 1000);
}

uint64_t aml_os_ticks_100ns(void)
{
    return clock_ns() / 100;
}

int aml_os_global_lock(int acquire)
{
    (void)acquire;
    return 1;                           /* (hardware-reduced ACPI has none) */
}

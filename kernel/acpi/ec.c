/* Rainyday: the ACPI embedded controller (ACPI 6.5 §12): the small
   microcontroller of most laptops (battery, lid, hotkeys, fans), reached
   through two I/O ports, its RAM an address space AML reads and writes
   (EmbeddedControl), its events "queries" (_Qxx methods) signalled by a
   GPE. Portable: the ports through aml_os_io. */
#include "acpi_ns.h"
#include "aml_os.h"
#include "../lib/string.h"

#define EC_OBF     0x01                 /* output buffer full: data for the host */
#define EC_IBF     0x02                 /* input buffer full: the EC has not taken it yet */
#define EC_SCI_EVT 0x20                 /* a query is waiting */
#define EC_READ    0x80
#define EC_WRITE   0x81
#define EC_QUERY   0x84

static struct {
    aml_node *dev;
    uint16_t data, cmd;                 /* (cmd: the status register when read) */
    int gpe;                            /* -1: none */
} ec = { 0, 0, 0, -1 };

static uint8_t status(void)
{
    uint64_t v = 0;
    aml_os_io(0, ec.cmd, 8, &v);
    return (uint8_t)v;
}

/* until the status bit is (set: 1) or (clear: 0); about half a second */
static int wait_for(uint8_t bit, int set)
{
    for (int i = 0; i < 50000; i++) {
        if (!!(status() & bit) == set)
            return 0;
        aml_os_stall_us(10);
    }
    return -1;
}

static int put(uint16_t port, uint8_t b)
{
    if (wait_for(EC_IBF, 0) < 0)
        return -1;
    uint64_t v = b;
    return aml_os_io(1, port, 8, &v);
}

static int get(uint8_t *b)
{
    uint64_t v = 0;
    if (wait_for(EC_OBF, 1) < 0)
        return -1;
    aml_os_io(0, ec.data, 8, &v);
    *b = (uint8_t)v;
    return 0;
}

static int ec_byte(int write, uint8_t addr, uint8_t *b)
{
    if (put(ec.cmd, write ? EC_WRITE : EC_READ) < 0 || put(ec.data, addr) < 0)
        return -1;
    return write ? put(ec.data, *b) : get(b);
}

/* the EmbeddedControl space: a byte at a time, little-endian */
static int ec_space(void *ctx, int write, uint64_t addr, int width, uint64_t *v)
{
    (void)ctx;
    if (!ec.dev || addr + (uint64_t)width / 8 > 256)
        return -1;
    int locked = aml_os_global_lock(1);
    int r = 0;
    uint64_t out = 0;
    for (int i = 0; i < width / 8 && r == 0; i++) {
        uint8_t b = write ? (uint8_t)(*v >> (8 * i)) : 0;
        r = ec_byte(write, (uint8_t)(addr + (uint64_t)i), &b);
        out |= (uint64_t)b << (8 * i);
    }
    if (locked)
        aml_os_global_lock(0);
    if (!write)
        *v = out;
    if (r < 0) {
        static int told;
        if (!told++)
            aml_os_log("acpi: the embedded controller does not answer\n");
    }
    return r;
}

/* the I/O ports of a resource template, in order (I/O and Fixed I/O) */
static int io_ports(aml_obj *crs, uint16_t *ports, int max)
{
    int n = 0;
    if (!crs || crs->type != AML_BUFFER)
        return 0;
    const uint8_t *b = crs->buf.data;
    for (uint32_t i = 0; i < crs->buf.len && n < max;) {
        uint8_t tag = b[i];
        if (tag & 0x80) {
            if (i + 3 > crs->buf.len)
                break;
            i += 3 + (uint32_t)(b[i + 1] | b[i + 2] << 8);
            continue;
        }
        uint8_t type = tag >> 3 & 15, len = tag & 7;
        if (type == 0x0F || i + 1 + len > crs->buf.len)
            break;
        if (type == 0x08 && len >= 7)           /* I/O: its minimum base */
            ports[n++] = (uint16_t)(b[i + 2] | b[i + 3] << 8);
        else if (type == 0x09 && len >= 3)      /* Fixed I/O */
            ports[n++] = (uint16_t)((b[i + 1] | b[i + 2] << 8) & 0x3FF);
        i += 1u + len;
    }
    return n;
}

static int is_ec(aml_node *n)
{
    aml_obj *o = 0;
    int yes = 0;
    aml_node *h = aml_find(n, "_HID");
    if (h && h->parent == n && aml_eval(h, 0, 0, &o) == 0 && o)
        yes = (o->type == AML_INTEGER && (uint32_t)o->integer == 0x090CD041) ||
              (o->type == AML_STRING && strcmp(o->str.data, "PNP0C09") == 0);
    aml_put(o);
    return yes;
}

static int find_ec(aml_node *n, void *arg)
{
    if (n->obj && n->obj->type == AML_DEVICE && is_ec(n) && (aml_sta(n) & 1)) {
        *(aml_node **)arg = n;
        return 1;
    }
    return 0;
}

int acpi_ec_init(void)
{
    aml_node *dev = 0;
    aml_walk(0, find_ec, &dev);
    if (!dev)
        return -1;
    aml_obj *crs = 0;
    uint16_t ports[2];
    if (aml_eval_path(dev, "_CRS", 0, 0, &crs) < 0 || io_ports(crs, ports, 2) < 2) {
        aml_put(crs);
        aml_os_log("acpi: an embedded controller without its two ports\n");
        return -1;
    }
    aml_put(crs);
    ec.dev = dev;
    ec.data = ports[0];
    ec.cmd = ports[1];
    uint64_t g;
    aml_node *gn = aml_find(dev, "_GPE");
    ec.gpe = gn && gn->parent == dev && aml_eval_int(dev, "_GPE", &g) == 0 ? (int)(g & 0xFF) : -1;
    aml_set_space(AML_SPACE_EC, ec_space, 0);
    aml_run_reg(AML_SPACE_EC);
    char path[64];
    aml_path(dev, path, sizeof path);
    aml_os_log("acpi: embedded controller %s at ports %#x, %#x, GPE %d\n", path, ec.data, ec.cmd, ec.gpe);
    return 0;
}

int acpi_ec_gpe(void)
{
    return ec.gpe;
}

/* the EC's GPE fired: each waiting query's _Qxx, until none waits */
void acpi_ec_query(void)
{
    if (!ec.dev)
        return;
    for (int n = 0; n < 32 && (status() & EC_SCI_EVT); n++) {
        uint8_t q = 0;
        if (put(ec.cmd, EC_QUERY) < 0 || get(&q) < 0 || q == 0)
            break;
        char name[5] = "_Q00";
        name[2] = "0123456789ABCDEF"[q >> 4];
        name[3] = "0123456789ABCDEF"[q & 15];
        aml_node *m = aml_find(ec.dev, name);
        if (m && m->parent == ec.dev) {
            aml_obj *r = 0;
            aml_eval(m, 0, 0, &r);
            aml_put(r);
        }
    }
}

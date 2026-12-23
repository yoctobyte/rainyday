/* Rainyday aarch64: UEFI firmware that describes the machine by ACPI alone
   (servers, most clouds): what the kernel wants to know, out of the static
   tables and written as the device tree it reads everywhere else. Runs in
   the EFI stub (arch/common/efi_stub.c: where it lies, no variables, no
   tables with addresses in them).
     MADT  the CPUs, the interrupt controller, its message frames or ITS
     GTDT  the timer's interrupts        FADT  PSCI, and how it is called
     SPCR  the serial console            MCFG  PCI's configuration space
   What only the DSDT's code tells comes later, from acpi_aml.c (the root
   pointer is passed on, "rainyday,rsdp"): virtio devices not on PCI, PCI's
   interrupt lines and I/O ports. PCI's windows are not looked for: the
   addresses the firmware gave out stay ("linux,pci-probe-only"). Nor is the IORT read: an ITS is taken to know a
   function by its bus, device and function number, as most do. */
#include <stdint.h>
#include "../../lib/string.h"
#include "../common/efi_stub.h"

/* the tables are packed, and fields not aligned */
static uint64_t le(const uint8_t *p, int n)
{
    uint64_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}
#define U16(p, at) ((uint32_t)le((p) + (at), 2))
#define U32(p, at) ((uint32_t)le((p) + (at), 4))
#define U64(p, at) le((p) + (at), 8)

/* ---- the tree ---- */

struct tree { uint32_t *p; char *names; uint32_t nnames; };
#define NAMES 1024                      /* room for the properties' names */

static void node(struct tree *t, const char *name)
{
    uint32_t n = 0;
    *t->p++ = be(1);
    char *to = (char *)t->p;
    do
        to[n] = name[n];
    while (name[n++]);
    while (n & 3)
        to[n++] = 0;
    t->p += n / 4;
}

static void end(struct tree *t)
{
    *t->p++ = be(2);
}

static uint32_t name_of(struct tree *t, const char *s)
{
    uint32_t n = 0;
    while (s[n++])
        ;
    for (uint32_t at = 0; at < t->nnames; at++)
        if (at + n <= t->nnames && efi_same(t->names + at, s, n))
            return at;
    memcpy(t->names + t->nnames, s, n);
    t->nnames += n;
    return t->nnames - n;
}

static void bytes(struct tree *t, const char *name, const void *data, uint32_t len)
{
    *t->p++ = be(3);
    *t->p++ = be(len);
    *t->p++ = be(name_of(t, name));
    if (len & 3)
        t->p[len / 4] = 0;
    memcpy(t->p, data, len);
    t->p += (len + 3) / 4;
}

static void text(struct tree *t, const char *name, const char *s)
{
    uint32_t n = 0;
    while (s[n++])
        ;
    bytes(t, name, s, n);
}

static void cells(struct tree *t, const char *name, const uint32_t *v, uint32_t n)
{
    *t->p++ = be(3);
    *t->p++ = be(n * 4);
    *t->p++ = be(name_of(t, name));
    while (n--)
        *t->p++ = be(*v++);
}

static void cell(struct tree *t, const char *name, uint32_t v)
{
    cells(t, name, &v, 1);
}

/* "reg" of n ranges, an address and a size each */
static void reg(struct tree *t, const uint64_t *v, uint32_t n)
{
    uint32_t c[8];
    for (uint32_t i = 0; i < 2 * n; i++) {
        c[2 * i] = (uint32_t)(v[i] >> 32);
        c[2 * i + 1] = (uint32_t)v[i];
    }
    cells(t, "reg", c, 4 * n);
}

/* a system interrupt's number as the controller's three cells */
static void line(uint32_t *c, uint32_t gsi, int edge)
{
    c[0] = gsi < 32;                    /* a CPU's own, or shared */
    c[1] = gsi - (gsi < 32 ? 16 : 32);
    c[2] = edge ? 1 : 4;
}

/* ---- the tables ---- */

static const uint8_t *table(const uint8_t *xsdt, uint32_t sig)
{
    uint32_t len = U32(xsdt, 4);
    for (uint32_t at = 36; at + 8 <= len; at += 8) {
        const uint8_t *t = (const uint8_t *)U64(xsdt, at);
        if (t && U32(t, 0) == sig)
            return t;
    }
    return 0;
}
#define SIG(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

enum { GICC = 11, GICD, MSI_FRAME, GICR, ITS };
/* the MADT's next entry of a kind after e (0: the first) */
static const uint8_t *entry(const uint8_t *madt, const uint8_t *e, int kind)
{
    const uint8_t *stop = madt + U32(madt, 4);
    for (e = e ? e + e[1] : madt + 44; e + 2 <= stop && e[1] >= 2 && e + e[1] <= stop; e += e[1])
        if (e[0] == kind)
            return e;
    return 0;
}

static void cpus(struct tree *t, const uint8_t *madt)
{
    node(t, "cpus");
    cell(t, "#address-cells", 2);
    cell(t, "#size-cells", 0);
    for (const uint8_t *e = 0; (e = entry(madt, e, GICC)); ) {
        if (e[1] < 76 || !(U32(e, 12) & 1))     /* (not enabled) */
            continue;
        uint32_t id[2] = { U32(e, 72), U32(e, 68) };
        node(t, "cpu");
        text(t, "device_type", "cpu");
        text(t, "enable-method", "psci");
        cells(t, "reg", id, 2);
        end(t);
    }
    end(t);
}

/* 0, or -1: not one this kernel drives */
static int gic(struct tree *t, const uint8_t *madt)
{
    const uint8_t *d = entry(madt, 0, GICD), *c = entry(madt, 0, GICC), *r = entry(madt, 0, GICR), *e;
    if (!d || !c)
        return -1;
    uint64_t v[4] = { U64(d, 8), 0x10000, 0, 0 };
    int v3 = r || d[20] >= 3;
    if (v3 && r) {
        v[2] = U64(r, 4);
        v[3] = U32(r, 12);
    } else if (v3) {                    /* (each CPU names its own: from the first to the last) */
        uint64_t lo = ~0ULL, hi = 0;
        for (e = 0; (e = entry(madt, e, GICC)); ) {
            uint64_t a = e[1] >= 68 && (U32(e, 12) & 1) ? U64(e, 60) : 0;
            if (a && a < lo)
                lo = a;
            if (a > hi)
                hi = a;
        }
        if (!hi)
            return -1;
        v[2] = lo;
        v[3] = hi - lo + 0x20000;
    } else {
        v[1] = 0x1000;
        v[2] = U64(c, 32);
        v[3] = 0x2000;
        if (!v[2])
            return -1;
    }
    node(t, "interrupt-controller");
    text(t, "compatible", v3 ? "arm,gic-v3" : "arm,gic-400");
    cell(t, "phandle", 1);
    cell(t, "#interrupt-cells", 3);
    cell(t, "#address-cells", 0);
    bytes(t, "interrupt-controller", "", 0);
    reg(t, v, 2);
    end(t);
    if ((e = entry(madt, 0, ITS))) {
        uint64_t its[2] = { U64(e, 8), 0x20000 };
        node(t, "its");
        text(t, "compatible", "arm,gic-v3-its");
        reg(t, its, 1);
        end(t);
    }
    if ((e = entry(madt, 0, MSI_FRAME))) {
        uint64_t f[2] = { U64(e, 8), 0x1000 };
        node(t, "v2m");
        text(t, "compatible", "arm,gic-v2m-frame");
        reg(t, f, 1);
        end(t);
    }
    return 0;
}

const uint32_t *efi_acpi_tree(struct system_table *st)
{
    static const struct guid g_acpi = { 0x8868E871, 0xE4F1, 0x11D3, { 0xBC, 0x22, 0, 0x80, 0xC7, 0x3C, 0x88, 0x81 } };
    const uint8_t *rsdp = 0, *xsdt = 0;
    for (uint64_t i = 0; i < st->ntables; i++)
        if (efi_same(&st->tables[i].g, &g_acpi, sizeof g_acpi))
            rsdp = st->tables[i].table;
    if (rsdp)
        xsdt = (const uint8_t *)U64(rsdp, 24);
    if (!xsdt) {
        efi_say(st, "rainyday: neither a device tree nor ACPI tables\n");
        return 0;
    }
    const uint8_t *madt = table(xsdt, SIG('A', 'P', 'I', 'C')), *fadt = table(xsdt, SIG('F', 'A', 'C', 'P')),
                  *gtdt = table(xsdt, SIG('G', 'T', 'D', 'T')), *spcr = table(xsdt, SIG('S', 'P', 'C', 'R')),
                  *mcfg = table(xsdt, SIG('M', 'C', 'F', 'G'));
    uint32_t psci = fadt && U32(fadt, 4) >= 131 ? U16(fadt, 129) : 0;   /* the boot flags: PSCI is there, by HVC */
    if (!madt || !gtdt || !(psci & 1)) {
        efi_say(st, "rainyday: ACPI without a MADT, a GTDT or PSCI: not a machine this knows\n");
        return 0;
    }

    uint32_t *out = efi_pages(st->boot, 128 * 1024);     /* (some 60 bytes a CPU) */
    char *names = efi_pages(st->boot, NAMES);
    if (!out || !names)
        return 0;
    for (int i = 0; i < 14; i++)        /* the header, and no reservations */
        out[i] = 0;
    struct tree t = { out + 14, names, 0 };
    node(&t, "");
    cell(&t, "#address-cells", 2);
    cell(&t, "#size-cells", 2);
    cell(&t, "interrupt-parent", 1);
    text(&t, "compatible", "rainyday,acpi");
    /* the board's name: who made the tables, and for what */
    char model[24];
    int n = 0;
    for (int i = 10; i < 24; i++) {
        if (i == 16)
            model[n++] = ' ';
        if (madt[i] > ' ' && madt[i] < 127)
            model[n++] = (char)madt[i];
    }
    memcpy(model + n, " (ACPI)", 8);
    text(&t, "model", model);

    node(&t, "chosen");
    cell(&t, "linux,pci-probe-only", 1);
    uint32_t root[2] = { (uint32_t)((uint64_t)rsdp >> 32), (uint32_t)(uint64_t)rsdp };
    cells(&t, "rainyday,rsdp", root, 2);
    if (spcr)
        text(&t, "stdout-path", "/serial");
    end(&t);

    cpus(&t, madt);
    if (gic(&t, madt) < 0) {
        efi_say(st, "rainyday: ACPI: no interrupt controller this knows\n");
        return 0;
    }

    node(&t, "psci");
    text(&t, "compatible", "arm,psci-1.0");
    text(&t, "method", psci & 2 ? "hvc" : "smc");
    end(&t);

    uint32_t c[12];                     /* secure, not secure, virtual, the hypervisor's */
    for (int i = 0; i < 4; i++)
        line(c + 3 * i, U32(gtdt, 48 + 8 * i), U32(gtdt, 52 + 8 * i) & 1);
    node(&t, "timer");
    text(&t, "compatible", "arm,armv8-timer");
    cells(&t, "interrupts", c, 12);
    end(&t);

    if (spcr && spcr[40] == 0) {        /* (in memory) */
        int kind = spcr[36], pl011 = kind == 3 || kind == 0xD || kind == 0xE;
        uint64_t at[2] = { U64(spcr, 44), 0x1000 };
        node(&t, "serial");
        text(&t, "compatible", pl011 ? "arm,pl011" : "ns16550a");
        reg(&t, at, 1);
        if (!pl011 && spcr[41] == 32) { /* (registers 32 bits apart, and as wide as the access said) */
            cell(&t, "reg-shift", 2);
            cell(&t, "reg-io-width", spcr[43] == 1 ? 1 : 4);
        }
        if (U32(spcr, 54)) {
            line(c, U32(spcr, 54), 0);
            cells(&t, "interrupts", c, 3);
        }
        end(&t);
    }

    for (uint32_t at = 44; mcfg && at + 16 <= U32(mcfg, 4); at += 16) {
        if (U16(mcfg, at + 8) || mcfg[at + 10])         /* (segment 0, from bus 0) */
            continue;
        uint64_t space[2] = { U64(mcfg, at), ((uint64_t)mcfg[at + 11] + 1) << 20 };
        node(&t, "pcie");
        text(&t, "compatible", "pci-host-ecam-generic");
        text(&t, "device_type", "pci");
        cell(&t, "#address-cells", 3);
        cell(&t, "#size-cells", 2);
        reg(&t, space, 1);
        end(&t);
        break;
    }
    end(&t);
    *t.p++ = be(9);

    uint32_t size = (uint32_t)(t.p - (out + 14)) * 4, strings = 56 + size;
    memcpy(t.p, names, t.nnames);
    out[0] = be(0xD00DFEED);
    out[1] = be(strings + t.nnames);
    out[2] = be(56);
    out[3] = be(strings);
    out[4] = be(40);
    out[5] = be(17);
    out[6] = be(16);
    out[8] = be(t.nnames);
    out[9] = be(size);
    return out;
}

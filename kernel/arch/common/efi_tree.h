/* Rainyday: a device tree made of ACPI's static tables (EFI_ACPI_TREE), in the
   EFI stub: what the arch's efi_acpi.c's have in common. Included by one file
   an arch; no variables, no tables with addresses in them (efi_stub.c). */
#ifndef RAINYDAY_EFI_TREE_H
#define RAINYDAY_EFI_TREE_H

#include <stdint.h>
#include "asm/layout.h"
#include "../../lib/string.h"
#include "efi_stub.h"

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

struct tree { uint32_t *p; char *names; uint32_t nnames; uint32_t *out; };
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
    uint32_t c[16];                     /* (4 ranges at most) */
    for (uint32_t i = 0; i < 2 * n; i++) {
        c[2 * i] = (uint32_t)(v[i] >> 32);
        c[2 * i + 1] = (uint32_t)v[i];
    }
    cells(t, "reg", c, 4 * n);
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

/* the MADT's next entry of a kind after e (0: the first) */
static const uint8_t *entry(const uint8_t *madt, const uint8_t *e, int kind)
{
    const uint8_t *stop = madt + U32(madt, 4);
    for (e = e ? e + e[1] : madt + 44; e + 2 <= stop && e[1] >= 2 && e + e[1] <= stop; e += e[1])
        if (e[0] == kind)
            return e;
    return 0;
}

/* the firmware's list of tables; 0: it says so */
static const uint8_t *find_xsdt(struct system_table *st, const uint8_t **root)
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
    *root = rsdp;
    return xsdt;
}

/* a tree begun: its root, open, and /chosen; 0, or -1: no memory */
static int tree_begin(struct tree *t, struct system_table *st, const uint8_t *madt, const uint8_t *rsdp, int serial)
{
    uint32_t *out = efi_pages(st->boot, 128 * 1024);     /* (some 60 bytes a CPU) */
    char *names = efi_pages(st->boot, NAMES);
    if (!out || !names)
        return -1;
    for (int i = 0; i < 14; i++)        /* the header, and no reservations */
        out[i] = 0;
    *t = (struct tree){ out + 14, names, 0, out };
    node(t, "");
    cell(t, "#address-cells", 2);
    cell(t, "#size-cells", 2);
    cell(t, "interrupt-parent", 1);
    text(t, "compatible", "rainyday,acpi");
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
    text(t, "model", model);

    node(t, "chosen");
    cell(t, "linux,pci-probe-only", 1);
    uint32_t root[2] = { (uint32_t)((uint64_t)rsdp >> 32), (uint32_t)(uint64_t)rsdp };
    cells(t, "rainyday,rsdp", root, 2);
    if (serial)
        text(t, "stdout-path", "/serial");
    end(t);
    return 0;
}

/* PCI's configuration space, by the MCFG */
static void pci_host_node(struct tree *t, const uint8_t *mcfg, const uint32_t *iommu_map, int cells_n)
{
    for (uint32_t at = 44; mcfg && at + 16 <= U32(mcfg, 4); at += 16) {
        if (U16(mcfg, at + 8) || mcfg[at + 10])         /* (segment 0, from bus 0) */
            continue;
        uint64_t space[2] = { U64(mcfg, at), ((uint64_t)mcfg[at + 11] + 1) << 20 };
        node(t, "pcie");
        text(t, "compatible", "pci-host-ecam-generic");
        text(t, "device_type", "pci");
        cell(t, "#address-cells", 3);
        cell(t, "#size-cells", 2);
        reg(t, space, 1);
        if (cells_n)
            cells(t, "iommu-map", iommu_map, cells_n);
        end(t);
        break;
    }
}

static const uint32_t *tree_end(struct tree *t)
{
    uint32_t *out = t->out;
    end(t);
    *t->p++ = be(9);

    uint32_t size = (uint32_t)(t->p - (out + 14)) * 4, strings = 56 + size;
    memcpy(t->p, t->names, t->nnames);
    out[0] = be(0xD00DFEED);
    out[1] = be(strings + t->nnames);
    out[2] = be(56);
    out[3] = be(strings);
    out[4] = be(40);
    out[5] = be(17);
    out[6] = be(16);
    out[8] = be(t->nnames);
    out[9] = be(size);
    return out;
}

#endif

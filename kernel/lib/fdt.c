/* Rainyday: the flattened device tree, read in place (fdt.h). */
#include <stdint.h>
#include <stddef.h>
#include "fdt.h"
#include "string.h"

#define FDT_MAGIC       0xD00DFEEDu
#define FDT_BEGIN_NODE  1
#define FDT_END_NODE    2
#define FDT_PROP        3
#define FDT_NOP         4
#define FDT_END         9

static const uint8_t *fdt;              /* the blob; 0: none */
static uint32_t total, o_struct, n_struct, o_strings, n_strings, o_rsv;

static uint32_t be32(const void *p)
{
    const uint8_t *b = p;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

uint64_t fdt_cells(const void *p, int cells)
{
    uint64_t v = 0;
    for (int i = 0; i < cells; i++)
        v = v << 32 | be32((const uint8_t *)p + 4 * i);
    return v;
}

int fdt_init(const void *blob)
{
    const uint8_t *b = blob;
    fdt = 0;
    if (!b || be32(b) != FDT_MAGIC)
        return -1;
    total = be32(b + 4);
    o_struct = be32(b + 8);
    o_strings = be32(b + 12);
    o_rsv = be32(b + 16);
    n_strings = be32(b + 32);
    n_struct = be32(b + 36);
    if (be32(b + 24) > 17 || total < 40 || total > (2u << 20) || (o_struct & 3) ||
        o_struct > total || n_struct > total - o_struct || n_struct < 8 ||
        o_strings > total || n_strings > total - o_strings || o_rsv > total - 16)
        return -1;
    fdt = b;
    return 0;
}

uint32_t fdt_size(void)
{
    return fdt ? total : 0;
}

int fdt_reserved(int i, uint64_t *addr, uint64_t *size)
{
    if (!fdt || (uint64_t)o_rsv + ((uint64_t)i + 1) * 16 > total)
        return -1;
    const uint8_t *e = fdt + o_rsv + i * 16;
    *addr = fdt_cells(e, 2);
    *size = fdt_cells(e + 8, 2);
    return *addr || *size ? 0 : -1;
}

/* ---- the structure block: tokens at offsets in it ---- */

static uint32_t token(uint32_t at)
{
    return at + 4 <= n_struct ? be32(fdt + o_struct + at) : FDT_END;
}

/* the token after the one at at */
static uint32_t step(uint32_t at)
{
    switch (token(at)) {
    case FDT_BEGIN_NODE:
        at += 4;
        while (at < n_struct && fdt[o_struct + at])
            at++;
        return (at + 4) & ~3u;          /* (its NUL too) */
    case FDT_PROP: {
        if (at + 12 > n_struct)
            return n_struct;
        uint32_t len = be32(fdt + o_struct + at + 4);
        return len > n_struct - at - 12 ? n_struct : (at + 12 + len + 3) & ~3u;
    }
    case FDT_END:
        return n_struct;
    }
    return at + 4;
}

int fdt_next(int node)
{
    if (!fdt || node < 0)
        return -1;
    for (uint32_t at = step((uint32_t)node); at < n_struct; at = step(at)) {
        uint32_t t = token(at);
        if (t == FDT_BEGIN_NODE)
            return (int)at;
        if (t == FDT_END)
            break;
    }
    return -1;
}

#define DEPTH 16

int fdt_parent(int node)
{
    int up[DEPTH], depth = 0;
    if (!fdt)
        return -1;
    for (uint32_t at = 0; at <= (uint32_t)node && at < n_struct; at = step(at)) {
        uint32_t t = token(at);
        if (t == FDT_BEGIN_NODE) {
            if (at == (uint32_t)node)
                return depth > 0 && depth <= DEPTH ? up[depth - 1] : -1;
            if (depth < DEPTH)
                up[depth] = (int)at;
            depth++;
        } else if (t == FDT_END_NODE) {
            depth--;
        } else if (t == FDT_END) {
            break;
        }
    }
    return -1;
}

const char *fdt_name(int node)
{
    return fdt && node >= 0 ? (const char *)fdt + o_struct + node + 4 : "";
}

const void *fdt_prop(int node, const char *name, int *len)
{
    if (!fdt || node < 0)
        return 0;
    for (uint32_t at = step((uint32_t)node); at < n_struct; at = step(at)) {
        uint32_t t = token(at);
        if (t == FDT_NOP)
            continue;
        if (t != FDT_PROP)
            break;                      /* (properties come before the children) */
        if (at + 12 > n_struct)
            break;
        uint32_t n = be32(fdt + o_struct + at + 4), s = be32(fdt + o_struct + at + 8);
        if (s >= n_strings || n > n_struct - at - 12)
            break;
        if (strncmp((const char *)fdt + o_strings + s, name, n_strings - s) == 0) {
            if (len)
                *len = (int)n;
            return fdt + o_struct + at + 12;
        }
    }
    return 0;
}

uint32_t fdt_u32(int node, const char *name, uint32_t otherwise)
{
    int n;
    const void *p = fdt_prop(node, name, &n);
    return p && n >= 4 ? be32(p) : otherwise;
}

/* one of the NUL-separated strings in p[0..n) is s */
static int has_string(const char *p, int n, const char *s)
{
    int l = (int)strlen(s) + 1;
    for (int i = 0; i + l <= n; i++) {
        if (memcmp(p + i, s, (size_t)l) == 0)
            return 1;
        while (i < n && p[i])
            i++;
    }
    return 0;
}

int fdt_is(int node, const char *compatible)
{
    int n;
    const char *p = fdt_prop(node, "compatible", &n);
    if (!p || !has_string(p, n, compatible))
        return 0;
    p = fdt_prop(node, "status", &n);
    return !p || has_string(p, n, "okay") || has_string(p, n, "ok");
}

int fdt_find(int after, const char *compatible)
{
    for (int n = fdt_next(after); n >= 0; n = fdt_next(n))
        if (fdt_is(n, compatible))
            return n;
    return -1;
}

int fdt_phandle(uint32_t phandle)
{
    for (int n = 0; fdt && n >= 0; n = fdt_next(n))
        if (fdt_u32(n, "phandle", 0) == phandle)
            return n;
    return -1;
}

int fdt_path(const char *path)
{
    if (!fdt)
        return -1;
    if (*path != '/') {                 /* an alias, up to a ':' (stdout-path's options) */
        char a[32];
        size_t i = 0;
        for (; path[i] && path[i] != ':' && i < sizeof a - 1; i++)
            a[i] = path[i];
        a[i] = 0;
        int n;
        const char *p = fdt_prop(fdt_path("/aliases"), a, &n);
        return p && n > 1 && *p == '/' && !p[n - 1] ? fdt_path(p) : -1;
    }
    int node = 0;
    for (;;) {
        while (*path == '/')
            path++;
        if (!*path || *path == ':')
            return node;
        size_t l = 0;
        while (path[l] && path[l] != '/' && path[l] != ':')
            l++;
        int n = fdt_next(node);
        for (; n >= 0; n = fdt_next(n)) {
            const char *name = fdt_name(n);
            if (fdt_parent(n) == node && strncmp(name, path, l) == 0 && (!name[l] || name[l] == '@'))
                break;
        }
        if (n < 0)
            return -1;
        node = n;
        path += l;
    }
}

int fdt_reg(int node, int i, uint64_t *addr, uint64_t *size)
{
    int bus = fdt_parent(node), n;
    if (bus < 0)
        return -1;
    int ac = (int)fdt_u32(bus, "#address-cells", 2), sc = (int)fdt_u32(bus, "#size-cells", 1);
    const uint8_t *r = fdt_prop(node, "reg", &n);
    if (!r || ac < 1 || ac > 2 || sc < 0 || sc > 2 || (i + 1) * (ac + sc) * 4 > n)
        return -1;
    uint64_t a = fdt_cells(r + i * (ac + sc) * 4, ac);
    *size = fdt_cells(r + (i * (ac + sc) + ac) * 4, sc);
    /* up through each bus: its ranges are { address there, address in the
       parent's, size } (none: not reachable; empty: the same) */
    for (int up; (up = fdt_parent(bus)) >= 0; bus = up) {
        int pc = (int)fdt_u32(up, "#address-cells", 2);
        sc = (int)fdt_u32(bus, "#size-cells", 1);
        r = fdt_prop(bus, "ranges", &n);
        if (!r || pc < 1 || pc > 2)
            return -1;
        int w = (ac + pc + sc) * 4, k = 0;
        for (; n && (k + 1) * w <= n; k++) {
            uint64_t from = fdt_cells(r + k * w, ac), len = fdt_cells(r + k * w + (ac + pc) * 4, sc);
            if (a >= from && a - from < len) {
                a = a - from + fdt_cells(r + k * w + ac * 4, pc);
                break;
            }
        }
        if (n && (k + 1) * w > n)
            return -1;
        ac = pc;
    }
    *addr = a;
    return 0;
}

int fdt_interrupt(int node, int i, uint32_t *c, int max)
{
    int n;
    const uint8_t *p = fdt_prop(node, "interrupts-extended", &n);
    if (p) {
        for (int at = 0; at + 4 <= n;) {
            int cells = (int)fdt_u32(fdt_phandle(be32(p + at)), "#interrupt-cells", 0);
            at += 4;
            if (cells < 1 || at + cells * 4 > n)
                return -1;
            if (i-- == 0) {
                for (int k = 0; k < cells && k < max; k++)
                    c[k] = be32(p + at + 4 * k);
                return cells;
            }
            at += cells * 4;
        }
        return -1;
    }
    p = fdt_prop(node, "interrupts", &n);
    if (!p)
        return -1;
    int parent = -1;
    for (int up = node; up >= 0 && parent < 0; up = fdt_parent(up)) {
        uint32_t ph = fdt_u32(up, "interrupt-parent", 0);
        if (ph)
            parent = fdt_phandle(ph);
    }
    int cells = (int)fdt_u32(parent, "#interrupt-cells", 0);
    if (cells < 1 || (i + 1) * cells * 4 > n)
        return -1;
    for (int k = 0; k < cells && k < max; k++)
        c[k] = be32(p + (i * cells + k) * 4);
    return cells;
}

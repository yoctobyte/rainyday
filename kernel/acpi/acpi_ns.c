/* Rainyday: the namespace put to use: devices initialised, the interrupt
   model chosen, PCI interrupt routing read, sleep states. Portable (it uses
   only aml.h and aml_os.h). */
#include "acpi_ns.h"
#include "aml_os.h"
#include "../lib/string.h"

/* ------------------------------------------------------------- devices */

static int is_initable(aml_node *n)
{
    return n->obj && (n->obj->type == AML_DEVICE || n->obj->type == AML_PROCESSOR ||
                      n->obj->type == AML_THERMAL);
}

static int own(aml_node *dev, const char *name)
{
    aml_node *n = aml_find(dev, name);
    return n && n->parent == dev;
}

static uint32_t n_ini;

static void init_below(aml_node *scope, int depth)
{
    for (aml_node *n = scope->child; n; n = n->next) {
        if (!is_initable(n)) {
            if (!n->obj && depth < 64)  /* a scope (\_SB, \_PR): the devices in it */
                init_below(n, depth + 1);
            continue;
        }
        uint32_t sta = aml_sta(n);
        if (!(sta & 1) && !(sta & 8))   /* not present, not working: nor what is below */
            continue;
        if ((sta & 1) && own(n, "_INI")) {
            aml_obj *r = 0;
            aml_eval_path(n, "_INI", 0, 0, &r);
            aml_put(r);
            n_ini++;
        }
        if (depth < 64)
            init_below(n, depth + 1);
    }
}

void acpi_ns_init_devices(void)
{
    aml_run_reg(AML_SPACE_MEMORY);
    aml_run_reg(AML_SPACE_IO);
    aml_run_reg(AML_SPACE_PCI);
    acpi_ec_init();                     /* (before _INI: methods there read it) */
    aml_node *sb = aml_find(0, "\\_SB");
    if (sb && own(sb, "_INI")) {
        aml_obj *r = 0;
        aml_eval_path(sb, "_INI", 0, 0, &r);
        aml_put(r);
    }
    init_below(aml_root, 0);
}

void acpi_ns_set_pic(int mode)
{
    aml_node *n = aml_find(0, "\\_PIC");
    if (!n)
        return;
    aml_obj *arg = aml_int((uint64_t)mode), *r = 0;
    if (arg)
        aml_eval(n, &arg, 1, &r);
    aml_put(r);
    aml_put(arg);
}

/* ----------------------------------------------------------- resources */

int acpi_res_irq(aml_obj *crs, int index, uint32_t *irq, uint8_t *level, uint8_t *low)
{
    if (!crs || crs->type != AML_BUFFER)
        return -1;
    const uint8_t *b = crs->buf.data;
    uint32_t len = crs->buf.len, i = 0;
    int seen = 0;
    while (i < len) {
        uint8_t tag = b[i];
        if (tag & 0x80) {               /* a large item */
            if (i + 3 > len)
                break;
            uint32_t n = (uint32_t)(b[i + 1] | b[i + 2] << 8);
            if (i + 3 + n > len)
                break;
            if (tag == 0x89 && n >= 6) {        /* Extended Interrupt */
                uint8_t flags = b[i + 3], count = b[i + 4];
                for (int k = 0; k < count && 5u + 4u * (uint32_t)k + 4 <= n + 3; k++, seen++)
                    if (seen == index) {
                        const uint8_t *p = b + i + 5 + 4 * k;
                        *irq = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
                               (uint32_t)p[3] << 24;
                        *level = !(flags & 2);
                        *low = (flags & 4) != 0;
                        return 0;
                    }
            }
            i += 3 + n;
        } else {                        /* a small item */
            uint8_t type = tag >> 3 & 15, n = tag & 7;
            if (type == 0x0F)           /* End Tag */
                break;
            if (type == 0x04 && n >= 2 && i + 1 + n <= len) {  /* IRQ */
                uint16_t m = (uint16_t)(b[i + 1] | b[i + 2] << 8);
                uint8_t flags = n >= 3 ? b[i + 3] : 1;          /* (none: edge, high) */
                if (m && seen++ == index) {
                    int bit = 0;
                    while (!(m >> bit & 1))
                        bit++;
                    *irq = (uint32_t)bit;
                    *level = !(flags & 1);
                    *low = (flags & 8) != 0;
                    return 0;
                }
            }
            i += 1u + n;
        }
    }
    return -1;
}

/* -------------------------------------------------------- PCI routing */

static struct acpi_prt *routes;
static int nroutes, routes_cap, routes_read;

static void add_route(const struct acpi_prt *r)
{
    if (nroutes == routes_cap) {
        int cap = routes_cap ? 2 * routes_cap : 64;
        struct acpi_prt *t = aml_os_alloc((size_t)cap * sizeof *t);
        if (!t)
            return;
        if (routes)
            memcpy(t, routes, (size_t)nroutes * sizeof *t);
        aml_os_free(routes);
        routes = t;
        routes_cap = cap;
    }
    routes[nroutes++] = *r;
}

/* a link the firmware left unset: the first interrupt _PRS offers, in
   the same descriptor, given to _SRS (ACPI 6.5 §6.2.13, §6.2.16) */
static int link_set(aml_node *link)
{
    aml_obj *prs = 0;
    if (aml_eval_path(link, "_PRS", 0, 0, &prs) < 0 || !prs || prs->type != AML_BUFFER) {
        aml_put(prs);
        return -1;
    }
    const uint8_t *b = prs->buf.data;
    uint8_t res[16];
    uint32_t n = 0;
    for (uint32_t i = 0; i < prs->buf.len && !n;) {
        uint8_t tag = b[i];
        if (tag & 0x80) {
            if (i + 3 > prs->buf.len)
                break;
            uint32_t len = (uint32_t)(b[i + 1] | b[i + 2] << 8);
            if (tag == 0x89 && len >= 6 && i + 3 + len <= prs->buf.len && b[i + 4] >= 1) {
                res[0] = 0x89;          /* Extended Interrupt, its first number */
                res[1] = 6;
                res[2] = 0;
                res[3] = b[i + 3];
                res[4] = 1;
                memcpy(res + 5, b + i + 5, 4);
                n = 9;
            }
            i += 3 + len;
        } else {
            uint8_t type = tag >> 3 & 15, len = tag & 7;
            if (type == 0x0F || i + 1 + len > prs->buf.len)
                break;
            if (type == 0x04 && len >= 2) {             /* IRQ: its lowest line */
                uint16_t m = (uint16_t)(b[i + 1] | b[i + 2] << 8);
                if (m) {
                    int bit = 0;
                    while (!(m >> bit & 1))
                        bit++;
                    res[0] = tag;
                    res[1] = (uint8_t)(1u << bit);
                    res[2] = (uint8_t)((1u << bit) >> 8);
                    if (len >= 3)
                        res[3] = b[i + 3];
                    n = 1u + len;
                }
            }
            i += 1u + len;
        }
    }
    aml_put(prs);
    if (!n)
        return -1;
    res[n++] = 0x79;                    /* End Tag (checksum 0) */
    res[n++] = 0;
    aml_obj *arg = aml_buffer(res, n), *r = 0;
    int ok = arg ? aml_eval_path(link, "_SRS", &arg, 1, &r) : -1;
    aml_put(r);
    aml_put(arg);
    return ok;
}

/* a link device's interrupt (PNP0C0F): its current resources */
static int link_irq(aml_node *link, uint32_t index, struct acpi_prt *r)
{
    aml_obj *crs = 0;
    uint32_t irq;
    if (aml_eval_path(link, "_CRS", 0, 0, &crs) < 0 || !crs) {
        aml_put(crs);
        return -1;
    }
    int ok = acpi_res_irq(crs, (int)index, &irq, &r->level, &r->low);
    aml_put(crs);
    if ((ok < 0 || irq == 0) && link_set(link) == 0 &&
        aml_eval_path(link, "_CRS", 0, 0, &crs) == 0) {
        ok = acpi_res_irq(crs, (int)index, &irq, &r->level, &r->low);
        aml_put(crs);
    }
    if (ok < 0 || irq == 0) {
        char path[64];
        aml_path(link, path, sizeof path);
        aml_os_log("acpi: interrupt link %s has no interrupt set\n", path);
        return -1;
    }
    r->gsi = irq;
    return 0;
}

static void read_prt(aml_node *bridge, uint16_t seg, uint8_t bus)
{
    aml_obj *prt = 0;
    if (aml_eval_path(bridge, "_PRT", 0, 0, &prt) < 0 || !prt || prt->type != AML_PACKAGE) {
        aml_put(prt);
        return;
    }
    for (uint32_t i = 0; i < prt->pkg.n; i++) {
        aml_obj *e = prt->pkg.elem[i] ? aml_deref(prt->pkg.elem[i]) : 0;
        uint64_t addr, pin, index;
        if (!e || e->type != AML_PACKAGE || e->pkg.n < 4 ||
            aml_to_int(e->pkg.elem[0], &addr) < 0 || aml_to_int(e->pkg.elem[1], &pin) < 0 ||
            aml_to_int(e->pkg.elem[3], &index) < 0) {
            aml_put(e);
            continue;
        }
        struct acpi_prt r = { seg, bus, (uint8_t)(addr >> 16 & 0x1F), (uint8_t)(pin & 3), 0, 1, 1 };
        aml_obj *src = e->pkg.elem[2];
        uint64_t zero;
        aml_node *link = 0;
        if (src && src->type == AML_REFERENCE && src->ref.kind == AML_REF_NODE)
            link = aml_resolve(src->ref.node);
        else if (src && src->type == AML_NAMEREF)
            link = aml_find(src->nameref.scope, src->nameref.path);
        else if (src && src->type == AML_STRING)
            link = aml_find(bridge, src->str.data);
        if (link) {
            if (link_irq(link, (uint32_t)index, &r) == 0)
                add_route(&r);
        } else if (aml_to_int(src, &zero) == 0 && zero == 0) {
            r.gsi = (uint32_t)index;    /* a GSI itself: level, active low */
            add_route(&r);
        }
        aml_put(e);
    }
    aml_put(prt);
}

static int prt_walk(aml_node *n, void *arg)
{
    (void)arg;
    if (!n->obj || n->obj->type != AML_DEVICE || !own(n, "_PRT"))
        return 0;
    for (aml_node *p = n; p && p != aml_root; p = p->parent)
        if (p->obj && p->obj->type == AML_DEVICE && !(aml_sta(p) & 1))
            return 0;                   /* (this or one above it is not there) */
    uint16_t seg;
    uint8_t bus;
    if (aml_pci_bus_below(n, &seg, &bus) == 0)
        read_prt(n, seg, bus);
    return 0;
}

int acpi_ns_pci_routes(struct acpi_prt **out)
{
    if (!routes_read) {
        routes_read = 1;
        aml_walk(0, prt_walk, 0);
    }
    *out = routes;
    return nroutes;
}

int acpi_ns_pci_route(uint16_t seg, uint8_t bus, uint8_t dev, uint8_t pin, struct acpi_prt *out)
{
    struct acpi_prt *r;
    int n = acpi_ns_pci_routes(&r);
    for (int i = 0; i < n; i++)
        if (r[i].seg == seg && r[i].bus == bus && r[i].dev == dev && r[i].pin == pin) {
            *out = r[i];
            return 0;
        }
    return -1;
}

/* -------------------------------------------------------------- sleep */

int acpi_ns_sleep_type(int state, uint8_t *a, uint8_t *b)
{
    char name[5] = "\\_S0";
    name[3] = (char)('0' + state);
    aml_obj *o = 0;
    uint64_t x, y = 0;
    if (aml_eval_path(0, name, 0, 0, &o) < 0 || !o || o->type != AML_PACKAGE || o->pkg.n < 1 ||
        aml_to_int(o->pkg.elem[0], &x) < 0) {
        aml_put(o);
        return -1;
    }
    if (o->pkg.n >= 2)
        aml_to_int(o->pkg.elem[1], &y);
    aml_put(o);
    *a = (uint8_t)(x & 7);
    *b = (uint8_t)(y & 7);
    return 0;
}

void acpi_ns_prepare_sleep(int state)
{
    static const char *const names[] = { "\\_PTS", "\\_GTS" };
    for (int i = 0; i < 2; i++) {
        aml_node *n = aml_find(0, names[i]);
        if (!n)
            continue;
        aml_obj *arg = aml_int((uint64_t)state), *r = 0;
        if (arg)
            aml_eval(n, &arg, 1, &r);
        aml_put(r);
        aml_put(arg);
    }
}

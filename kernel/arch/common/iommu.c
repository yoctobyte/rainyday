/* Rainyday: the IOMMU behind dev/iommu.h where the device tree tells of it:
   the half that is the same for ARM's and RISC-V's (iommu.h).

   A message interrupt is a write, and is translated as any other: each
   domain has the page of the interrupt controller's register for them at
   MSI_IOVA (where Linux has it, for the programs that know), which its owner
   can neither map nor unmap. Whether the controller then checks who sent it is
   its own matter (msi_checked). */
#include <stdint.h>
#include "asm/iopte.h"
#include "iommu.h"
#include "common.h"
#include "../../dev/pci.h"
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../mm.h"

#define MSI_IOVA    0x08000000UL
#define MSI_SIZE    0x00100000UL        /* (Linux keeps as much from its programs) */

static int on, off_wanted;
static uint8_t ids_used[256 / 8] = { 1 };

int iommu_param(const char *s)
{
    if (strcmp(s, "off") != 0)
        return -1;
    off_wanted = 1;
    return 0;
}

int iommu_present(void) { return on; }
uint64_t iommu_iova_limit(void) { return 1UL << iommu_hw_iova_bits(); }
void iommu_irq_init(void) {}
void iommu_open(void) { iommu_hw_early(); }

/* (without messages at all a gated device has its line only) */
int iommu_irq_remapped(void) { return on && (msi_checked() || !msi_doorbell()); }

/* (what firmware reserves for a device is not read) */
int iommu_rmrr(const struct pci_dev *p, int n, uint64_t *base, uint64_t *limit)
{
    (void)p; (void)n; (void)base; (void)limit;
    return -1;
}

void iommu_flush(void)
{
    if (on)
        iommu_hw_flush();
}

/* ---- streams ---- */

/* the tree's iommu-map: functions from first on, how many, whose, from which stream */
#define NMAP 8
static struct { uint32_t first, count, sid; struct iommu_unit *u; } maps[NMAP];
static int nmap;

/* the place in maps of the function numbered rid (bus, device, function) */
static int map_of(uint32_t rid)
{
    for (int i = 0; i < nmap; i++)
        if (rid >= maps[i].first && rid - maps[i].first < maps[i].count)
            return i;
    return -1;
}

static int stream(const struct pci_dev *p, struct iommu_unit **u, uint32_t *sid)
{
    uint32_t rid = (uint32_t)p->bus << 8 | (uint32_t)p->dev << 3 | p->fn;
    int i = map_of(rid);
    if (i < 0)
        return -1;
    *u = maps[i].u;
    *sid = rid - maps[i].first + maps[i].sid;
    return 0;
}

/* (firmware may name only the buses it found: a function that is in none is
   not confined, and the gate does not take it: iommu_covers) */
static int maps_read(void)
{
    int n, bus_max, host = pci_host(&bus_max);
    const uint8_t *m = fdt_prop(host, "iommu-map", &n);
    if (host < 0 || !m || n > NMAP * 16 || (fdt_u32(host, "iommu-map-mask", ~0u) & 0xFFFF) != 0xFFFF)
        return -1;
    for (int i = 0; (i + 1) * 16 <= n; i++, m += 16) {
        int node = fdt_phandle((uint32_t)fdt_cells(m + 4, 1));
        uint32_t first = (uint32_t)fdt_cells(m, 1), sid = (uint32_t)fdt_cells(m + 8, 1), count = (uint32_t)fdt_cells(m + 12, 1);
        int bits = 0;
        struct iommu_unit *u = iommu_hw_unit(node, &bits);
        if (!u || !count || first > 0xFFFF)
            continue;
        if (count > 0x10000 - first)
            count = 0x10000 - first;
        if (((uint64_t)sid + count - 1) >> bits)
            return -1;
        maps[nmap].first = first;
        maps[nmap].count = count;
        maps[nmap].sid = sid;
        maps[nmap++].u = u;
    }
    return nmap ? 0 : -1;
}

int iommu_covers(const struct pci_dev *p)
{
    struct iommu_unit *u;
    uint32_t sid;
    return on && stream(p, &u, &sid) == 0;
}

static int set(const struct pci_dev *p, int what, const struct iommu_domain *d)
{
    struct iommu_unit *u;
    uint32_t sid;
    return !on || stream(p, &u, &sid) < 0 ? -ENODEV : iommu_hw_set(u, sid, what, d);
}

int iommu_attach(struct iommu_domain *d, const struct pci_dev *p) { return set(p, IOMMU_DOMAIN, d); }
void iommu_pass(const struct pci_dev *p) { set(p, IOMMU_PASS, 0); }

void iommu_detach(const struct pci_dev *p)
{
    if (on && set(p, IOMMU_BLOCKED, 0) < 0)
        kprintf("rainyday: iommu: %02x:%02x.%x could not be blocked\n", p->bus, p->dev, p->fn);
}

int iommu_context_is(const struct pci_dev *p, const struct iommu_domain *d)
{
    struct iommu_unit *u;
    uint32_t sid;
    if (!on)
        return IOMMU_PASS;
    if (stream(p, &u, &sid) < 0)
        return -1;
    int is = iommu_hw_is(u, sid, d);
    return is == IOMMU_DOMAIN && !d ? -1 : is;
}

/* a message's address as p must write it */
void iommu_msi_address(const struct pci_dev *p, uint64_t *address)
{
    struct iommu_unit *u;
    uint32_t sid;
    if (on && stream(p, &u, &sid) == 0 && iommu_hw_is(u, sid, 0) == IOMMU_DOMAIN)
        *address = MSI_IOVA + (*address & (PAGE_SIZE - 1));
}

/* ---- domains ---- */

/* the lowest bit of the address the top table's index is */
static int top_shift(void) { return 12 + 9 * (iommu_hw_levels() - 1); }

static uint64_t *walk(struct iommu_domain *d, uint64_t iova, int make)
{
    uint64_t pa = d->root;
    for (int shift = top_shift(); shift > 12; shift -= 9) {
        uint64_t *e = (uint64_t *)P2V(pa) + (iova >> shift & 511);
        if (!IOPTE_THERE(*e)) {
            uint64_t n = make ? frame_alloc() : 0;
            if (!n)
                return 0;
            iommu_hw_seen(P2V(n), PAGE_SIZE);
            *e = iopte_table(n);
            iommu_hw_seen(e, 8);
        }
        pa = IOPTE_PA(*e);
    }
    return (uint64_t *)P2V(pa) + (iova >> 12 & 511);
}

static int kept_iova(uint64_t iova) { return iova - MSI_IOVA < MSI_SIZE; }

static int map(struct iommu_domain *d, uint64_t iova, uint64_t page)
{
    uint64_t *e = walk(d, iova, 1);
    if (!e)
        return -ENOMEM;
    if (IOPTE_THERE(*e))
        return -EEXIST;
    *e = page;
    iommu_hw_seen(e, 8);
    return 0;
}

int iommu_map(struct iommu_domain *d, uint64_t iova, uint64_t pa, int flags)
{
    if ((iova | pa) & (PAGE_SIZE - 1) || iova >= iommu_iova_limit() || kept_iova(iova))
        return -EINVAL;
    return map(d, iova, iopte_page(pa, (flags & IOMMU_WRITE) != 0, 0));
}

uint64_t iommu_unmap(struct iommu_domain *d, uint64_t iova)
{
    uint64_t *e = iova >= iommu_iova_limit() || kept_iova(iova) ? 0 : walk(d, iova, 0);
    if (!e || !IOPTE_THERE(*e))
        return 0;
    uint64_t pa = IOPTE_PA(*e);
    *e = 0;
    iommu_hw_seen(e, 8);
    return pa;
}

/* each page of the owner's; gone: the tables go too */
static void each(uint64_t pa, int shift, uint64_t iova, void (*leaf)(uint64_t pa, void *arg), void *arg, int gone)
{
    uint64_t *t = P2V(pa);
    for (uint64_t i = 0; i < 512; i++) {
        uint64_t at = iova + (i << shift);
        if (!IOPTE_THERE(t[i]))
            continue;
        if (shift > 12)
            each(IOPTE_PA(t[i]), shift - 9, at, leaf, arg, gone);
        else if (!kept_iova(at))
            leaf(IOPTE_PA(t[i]), arg);
    }
    if (gone)
        frame_free(pa);
}

void iommu_domain_each(struct iommu_domain *d, void (*leaf)(uint64_t pa, void *arg), void *arg)
{
    if (d)
        each(d->root, top_shift(), 0, leaf, arg, 0);
}

static void give(uint64_t pa, void *arg)
{
    void (*leaf)(uint64_t) = *(void (**)(uint64_t))arg;
    if (leaf)
        leaf(pa);
}

void iommu_domain_free(struct iommu_domain *d, void (*leaf)(uint64_t pa))
{
    if (!d)
        return;
    iommu_flush();                      /* (no device is on it any more: nothing is walked, or known, after this) */
    if (d->root)
        each(d->root, top_shift(), 0, give, &leaf, 1);
    if (d->hw)
        iommu_hw_domain_gone(d);
    ids_used[d->id / 8] &= (uint8_t)~(1 << d->id % 8);
    kfree(d);
}

struct iommu_domain *iommu_domain_new(void)
{
    int id = 1;
    while (id < 256 && (ids_used[id / 8] >> id % 8 & 1))
        id++;
    struct iommu_domain *d = on && id < 256 ? kzalloc(sizeof *d) : 0;
    if (!d)
        return 0;
    ids_used[id / 8] |= (uint8_t)(1 << id % 8);
    d->id = id;
    d->root = frame_alloc();
    uint64_t door = msi_doorbell();
    if (!d->root || (door && map(d, MSI_IOVA, iopte_page(PAGE_ROUND_DOWN(door), 1, 1)) < 0) || iommu_hw_domain(d) < 0) {
        iommu_domain_free(d, 0);
        return 0;
    }
    iommu_hw_seen(P2V(d->root), PAGE_SIZE);
    return d;
}

/* ---- on and off ---- */

void iommu_shutdown(void)
{
    if (on)
        iommu_hw_off();
}

void iommu_resume(void)
{
    if (on && iommu_hw_on() < 0)
        kprintf("rainyday: iommu: the %s did not come back: no device is given out any more\n", iommu_hw_name);
}

void iommu_init(void)
{
    int n = off_wanted ? 0 : iommu_hw_find();
    if (!n)
        return;
    if (maps_read() < 0) {
        kprintf("rainyday: iommu: %s, but PCI does not go through it: not used\n", iommu_hw_name);
        return;
    }
    if (iommu_hw_on() < 0) {
        kprintf("rainyday: iommu: the %s did not start\n", iommu_hw_name);
        iommu_hw_off();
        return;
    }
    on = 1;
    pci_groups_init();                  /* ACS on; what it can tell apart (the gate asks) */
    struct pci_dev d;
    for (int i = 0; pci_find_reserved(i, &d) == 0; i++)
        if (iommu_covers(&d))
            iommu_detach(&d);
    kprintf("rainyday: iommu: %s, %d unit%s; the kernel's devices pass through, gated ones are confined\n", iommu_hw_name, n,
            n > 1 ? "s" : "");
}

/* Gibux x86-64: Intel VT-d, the IOMMU behind dev/iommu.h. The DMAR table
   (ACPI) lists the remapping units; each translates the DMA of the PCI
   devices in its scope through one shared root table: bus -> context
   table -> per device (devfn) either pass-through (the devices the kernel
   drives), absent (a device kept for the gate and not owned: its DMA is
   blocked), or a domain's second-level page tables (a gated device and
   the memory its owner mapped). Legacy (not scalable) mode, 4 KiB pages,
   global invalidations through the registers; faults are reported by a
   message interrupt and logged. No interrupt remapping. Intel's VT-d
   specification is the reference. */
#include <stdint.h>
#include "apic.h"
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/pci.h"
#include "../../dev/iommu.h"
#include "../../dev/pci.h"
#include "../../mm.h"
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../lib/string.h"

#define NUNIT 4

/* registers */
#define R_CAP     0x08
#define R_ECAP    0x10
#define R_GCMD    0x18
#define R_GSTS    0x1C
#define R_RTADDR  0x20
#define R_CCMD    0x28
#define R_FSTS    0x34
#define R_FECTL   0x38
#define R_FEDATA  0x3C
#define R_FEADDR  0x40
#define R_FEUADDR 0x44
#define GCMD_TE   (1u << 31)
#define GCMD_SRTP (1u << 30)
#define GCMD_WBF  (1u << 27)
#define GSTS_KEEP 0x96FFFFFFu           /* the status bits a command write carries over */

#define SL_R  1ULL
#define SL_W  2ULL
#define ADDR_MASK 0x000FFFFFFFFFF000ULL

struct unit {
    volatile uint8_t *regs;
    uint64_t cap, ecap;
    int all;                            /* INCLUDE_PCI_ALL: every device not in another unit's scope */
};

struct iommu_domain {
    uint64_t root;                      /* its top page table (physical) */
    uint16_t id;
};

static struct unit units[NUNIT];
static int nunits, levels, agaw, on, disabled;
static uint64_t root_table;             /* 256 root entries (physical) */
static uint64_t ctx_table[256];         /* per bus, its context table (physical), made on use */
static uint16_t next_id = 2;            /* (1: pass-through) */

int iommu_param(const char *s)
{
    if (strcmp(s, "off") == 0)
        disabled = 1;
    else if (strcmp(s, "on") != 0)
        return -1;
    return 0;
}

int iommu_present(void)
{
    return on;
}

uint64_t iommu_iova_limit(void)
{
    return 1ULL << (12 + 9 * levels);
}

static uint32_t rd32(struct unit *u, int r) { return readl(u->regs + r); }
static uint64_t rd64(struct unit *u, int r) { return readq(u->regs + r); }
static void wr32(struct unit *u, int r, uint32_t v) { writel(v, u->regs + r); }
static void wr64(struct unit *u, int r, uint64_t v) { writeq(v, u->regs + r); }

/* the units that do not snoop the processor's caches when they walk
   tables need the lines written back */
static void flush_lines(void *p, uint64_t n)
{
    for (int i = 0; i < nunits; i++)
        if (!(units[i].ecap & 1)) {
            for (uint64_t a = (uint64_t)p & ~63ULL; a < (uint64_t)p + n; a += 64)
                __asm__ volatile ("clflush (%0)" : : "r"(a) : "memory");
            __asm__ volatile ("" : : : "memory");
            return;
        }
}

static int wait_status(struct unit *u, uint32_t bit, int set)
{
    for (int i = 0; i < 10000000; i++)
        if (((rd32(u, R_GSTS) & bit) != 0) == set)
            return 0;
    return -1;
}

static void command(struct unit *u, uint32_t bit, int set)
{
    uint32_t st = rd32(u, R_GSTS) & GSTS_KEEP;
    wr32(u, R_GCMD, set ? st | bit : st & ~bit);
    wait_status(u, bit == GCMD_SRTP ? (1u << 30) : bit == GCMD_WBF ? (1u << 27) : bit, bit == GCMD_WBF ? 0 : set);
}

/* everything cached about contexts and translations: gone (all units) */
void iommu_flush(void)
{
    if (!on)
        return;
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        if (u->cap & (1 << 4))          /* RWBF: write buffers first */
            command(u, GCMD_WBF, 1);
        wr64(u, R_CCMD, 1ULL << 63 | 1ULL << 61);           /* context cache: global */
        while (rd64(u, R_CCMD) >> 63)
            ;
        int iotlb = (int)((u->ecap >> 8) & 0x3FF) * 16 + 8;
        wr64(u, iotlb, 1ULL << 63 | 1ULL << 60 | 3ULL << 48);   /* IOTLB: global, drain */
        while (rd64(u, iotlb) >> 63)
            ;
    }
}

/* ---- faults ---- */

static void fault_irq(void)
{
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        uint32_t fsts = rd32(u, R_FSTS);
        if (!fsts)
            continue;
        int fro = (int)((u->cap >> 24) & 0x3FF) * 16, nfr = (int)((u->cap >> 40) & 0xFF) + 1;
        for (int r = 0; r < nfr; r++) {
            uint64_t hi = rd64(u, fro + 16 * r + 8);
            if (!(hi >> 63))
                continue;
            uint64_t lo = rd64(u, fro + 16 * r);
            uint16_t sid = (uint16_t)hi;
            kprintf("gibux: iommu: blocked a DMA %s by 0000:%02x:%02x.%d at %#llx (reason %u)\n",
                    (hi >> 62) & 1 ? "read" : "write", sid >> 8, (sid >> 3) & 31, sid & 7,
                    (unsigned long long)(lo & ~0xFFFULL), (unsigned)((hi >> 32) & 0xFF));
            wr64(u, fro + 16 * r + 8, 1ULL << 63);       /* recorded: cleared */
        }
        wr32(u, R_FSTS, fsts);
    }
}

/* ---- the tables ---- */

static uint64_t *table(uint64_t pa) { return P2V(pa); }

/* a device's context entry (two words), its bus's table made if need be */
static uint64_t *context(uint8_t bus, uint8_t devfn)
{
    if (!ctx_table[bus]) {
        uint64_t t = frame_alloc();
        if (!t)
            return 0;
        ctx_table[bus] = t;
        uint64_t *root = table(root_table);
        root[2 * bus] = t | 1;
        flush_lines(&root[2 * bus], 16);
    }
    return table(ctx_table[bus]) + 2 * devfn;
}

static void set_context(uint8_t bus, uint8_t devfn, uint64_t lo, uint64_t hi)
{
    uint64_t *c = context(bus, devfn);
    if (!c)
        return;
    c[0] = 0;                           /* (absent while it changes) */
    c[1] = hi;
    c[0] = lo;
    flush_lines(c, 16);
}

/* every device the kernel may drive: through untranslated (pass-through),
   on every bus that has a device; the ones kept for the gate: absent */
static void pass_through_all(void)
{
    uint16_t kept[8];                   /* bus << 8 | devfn */
    int nkept = 0;
    struct pci_dev d;
    while (nkept < 8 && pci_find_reserved(nkept, &d) == 0) {
        kept[nkept] = (uint16_t)(d.bus << 8 | d.dev << 3 | d.fn);
        nkept++;
    }
    for (int bus = 0; bus < 256; bus++) {
        int any = 0;
        for (int dev = 0; dev < 32 && !any; dev++)
            any = (pci_cfg_read32((uint8_t)bus, (uint8_t)dev, 0, 0) & 0xFFFF) != 0xFFFF;
        if (!any)
            continue;
        for (int devfn = 0; devfn < 256; devfn++) {
            int gated = 0;
            for (int k = 0; k < nkept; k++)
                gated |= kept[k] == (bus << 8 | devfn);
            if (!gated)
                set_context((uint8_t)bus, (uint8_t)devfn, 2 << 2 | 1, (uint64_t)agaw | 1 << 8);
        }
    }
}

struct iommu_domain *iommu_domain_new(void)
{
    if (!on)
        return 0;
    struct iommu_domain *d = kzalloc(sizeof *d);
    if (!d)
        return 0;
    d->root = frame_alloc();
    if (!d->root) {
        kfree(d);
        return 0;
    }
    d->id = next_id++;
    return d;
}

/* the leaf entry for iova, the tables on the way made if make */
static uint64_t *walk(struct iommu_domain *d, uint64_t iova, int make)
{
    uint64_t pa = d->root;
    for (int l = levels; l > 1; l--) {
        uint64_t *t = table(pa);
        int i = (int)((iova >> (12 + 9 * (l - 1))) & 511);
        if (!(t[i] & (SL_R | SL_W))) {
            if (!make)
                return 0;
            uint64_t n = frame_alloc();
            if (!n)
                return 0;
            t[i] = n | SL_R | SL_W;
            flush_lines(&t[i], 8);
        }
        pa = t[i] & ADDR_MASK;
    }
    return table(pa) + ((iova >> 12) & 511);
}

int iommu_map(struct iommu_domain *d, uint64_t iova, uint64_t pa, int flags)
{
    if ((iova | pa) & (PAGE_SIZE - 1) || iova >= iommu_iova_limit())
        return -EINVAL;
    uint64_t *e = walk(d, iova, 1);
    if (!e)
        return -ENOMEM;
    if (*e & (SL_R | SL_W))
        return -EEXIST;
    *e = pa | SL_R | (flags & IOMMU_WRITE ? SL_W : 0);
    flush_lines(e, 8);
    return 0;
}

uint64_t iommu_unmap(struct iommu_domain *d, uint64_t iova)
{
    uint64_t *e = walk(d, iova, 0);
    if (!e || !(*e & (SL_R | SL_W)))
        return 0;
    uint64_t pa = *e & ADDR_MASK;
    *e = 0;
    flush_lines(e, 8);
    return pa;
}

static void free_level(uint64_t pa, int l, void (*leaf)(uint64_t pa))
{
    uint64_t *t = table(pa);
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & (SL_R | SL_W)))
            continue;
        if (l > 1)
            free_level(t[i] & ADDR_MASK, l - 1, leaf);
        else if (leaf)
            leaf(t[i] & ADDR_MASK);
    }
    frame_free(pa);
}

void iommu_domain_free(struct iommu_domain *d, void (*leaf)(uint64_t pa))
{
    if (!d)
        return;
    free_level(d->root, levels, leaf);
    kfree(d);
}

int iommu_attach(struct iommu_domain *d, const struct pci_dev *p)
{
    if (!on)
        return -ENODEV;
    set_context(p->bus, (uint8_t)(p->dev << 3 | p->fn), d->root | 1, (uint64_t)agaw | (uint64_t)d->id << 8);
    iommu_flush();
    return 0;
}

void iommu_detach(const struct pci_dev *p)
{
    if (!on)
        return;
    set_context(p->bus, (uint8_t)(p->dev << 3 | p->fn), 0, 0);
    iommu_flush();
}

/* ---- finding and starting them ---- */

struct dmar_head {
    char sig[4];
    uint32_t length;
    uint8_t revision, checksum;
    char oem[6], oem_table[8];
    uint32_t oem_rev, creator, creator_rev;
    uint8_t host_width, flags;
    uint8_t reserved[10];
} __attribute__((packed));

struct drhd {
    uint16_t type, length;
    uint8_t flags, size;
    uint16_t segment;
    uint64_t base;
} __attribute__((packed));

void iommu_init(void)
{
    const struct dmar_head *t = acpi.dmar;
    if (!t || disabled || !pci_present())
        return;
    const uint8_t *p = (const uint8_t *)t + sizeof *t, *end = (const uint8_t *)t + t->length;
    while (p + 4 <= end && nunits < NUNIT) {
        const struct drhd *h = (const struct drhd *)p;
        if (h->length < 4)
            break;
        if (h->type == 0 && h->segment == 0) {          /* a remapping unit, segment 0 */
            struct unit *u = &units[nunits];
            if (!(u->regs = ioremap(h->base, 0x1000)))
                return;
            u->cap = rd64(u, R_CAP);
            u->ecap = rd64(u, R_ECAP);
            u->all = h->flags & 1;
            nunits++;
        }
        p += h->length;
    }
    if (!nunits)
        return;
    /* what every unit can do: 3- or 4-level tables, pass-through */
    int sagaw = 0x1F, pt = 1;
    for (int i = 0; i < nunits; i++) {
        sagaw &= (int)((units[i].cap >> 8) & 0x1F);
        pt &= (int)((units[i].ecap >> 6) & 1);
    }
    if (sagaw & 4)
        levels = 4, agaw = 2;
    else if (sagaw & 2)
        levels = 3, agaw = 1;
    if (!levels || !pt) {
        kprintf("gibux: iommu: VT-d without %s: not used\n", !levels ? "3- or 4-level tables" : "pass-through");
        return;
    }
    if (!(root_table = frame_alloc()))
        return;
    on = 1;                             /* (iommu_flush and set_context need it) */
    pass_through_all();
    flush_lines(table(root_table), PAGE_SIZE);
    int vec = msi_alloc(fault_irq);
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        if (rd32(u, R_GSTS) & GCMD_TE)  /* (left on by the firmware) */
            command(u, GCMD_TE, 0);
        wr64(u, R_RTADDR, root_table);
        command(u, GCMD_SRTP, 1);
        if (vec >= 0) {
            uint64_t ma;
            uint32_t md;
            pci_msi_message(vec, &ma, &md);
            wr32(u, R_FEDATA, md);
            wr32(u, R_FEADDR, (uint32_t)ma);
            wr32(u, R_FEUADDR, (uint32_t)(ma >> 32));
            wr32(u, R_FECTL, 0);        /* unmasked */
        }
    }
    iommu_flush();
    for (int i = 0; i < nunits; i++)
        command(&units[i], GCMD_TE, 1);
    kprintf("gibux: iommu: VT-d, %d unit%s, %d-level tables; the kernel's devices pass through, gated ones are confined\n",
            nunits, nunits > 1 ? "s" : "", levels);
}

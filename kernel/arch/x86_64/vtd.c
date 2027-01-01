/* Rainyday x86-64: Intel VT-d, the IOMMU behind dev/iommu.h. The DMAR table
   (ACPI) lists the remapping units; each translates the DMA of the PCI
   devices in its scope through one shared root table: bus -> context
   table -> per device (devfn) either pass-through (the devices the kernel
   drives), absent (a device kept for the gate and not owned: its DMA is
   blocked), or a domain's second-level page tables (a gated device and
   the memory its owner mapped). Legacy (not scalable) mode, 4 KiB pages,
   global invalidations (through the registers, or the queue once it is
   on); faults are reported by a message interrupt and logged.

   Interrupt remapping, where every unit has it (and queued invalidation,
   which it needs): one table of 256 entries, entry n for vector n, each
   checking the requester id of whoever sends it. Compatibility-format
   interrupts are blocked once the kernel's own sources are remapped, so
   a gated device cannot forge one. Intel's VT-d specification is the
   reference. */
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
#define R_IQH     0x80
#define R_IQT     0x88
#define R_IQA     0x90
#define R_IRTA    0xB8
#define GCMD_TE   (1u << 31)
#define GCMD_SRTP (1u << 30)
#define GCMD_WBF  (1u << 27)
#define GCMD_QIE  (1u << 26)
#define GCMD_IRE  (1u << 25)
#define GCMD_SIRTP (1u << 24)
#define GCMD_CFI  (1u << 23)
#define GSTS_KEEP 0x96FFFFFFu           /* the status bits a command write carries over */

#define SL_R  1ULL
#define SL_W  2ULL
#define ADDR_MASK 0x000FFFFFFFFFF000ULL

struct unit {
    volatile uint8_t *regs;
    uint64_t cap, ecap;
    int all;                            /* INCLUDE_PCI_ALL: every device not in another unit's scope */
    uint64_t iq;                        /* its invalidation queue (physical; 0: registers) */
    unsigned iq_tail;
};

struct iommu_domain {
    uint64_t root;                      /* its top page table (physical) */
    uint16_t id;
};

static struct unit units[NUNIT];
static int nunits, levels, agaw, on, disabled, found;
static int ir;                          /* interrupts remapped */
static uint64_t irt;                    /* the remapping table: 256 entries (physical) */
static uint64_t wait_frame;             /* where invalidation waits write their status */
#define NIOAPIC 4
static int nioapic_sid;                 /* the I/O APICs the DMAR names: id -> requester id */
static uint8_t ioapic_ids[NIOAPIC];
static uint16_t ioapic_sids[NIOAPIC];
static uint64_t root_table;             /* 256 root entries (physical) */
static uint64_t ctx_table[256];         /* per bus, its context table (physical), made on use */
/* domain ids in use (0 and 1 kept: 1 is pass-through's), taken lowest
   first and given back when a domain goes, so a container opened and
   closed 65536 times does not wrap onto live domains' cached
   translations; no more than the smallest unit offers (CAP.ND) (the second
   audit's gate M6) */
static uint8_t ids_used[65536 / 8];

static int domain_ids(void)
{
    int n = 65536;
    for (int i = 0; i < nunits; i++) {
        int k = 1 << (4 + 2 * (int)(units[i].cap & 7));
        if (k < n)
            n = k;
    }
    return n;
}

static int id_take(void)
{
    int n = domain_ids();
    for (int id = 2; id < n; id++)
        if (!(ids_used[id / 8] & (1 << (id % 8)))) {
            ids_used[id / 8] |= (uint8_t)(1 << (id % 8));
            return id;
        }
    return -1;
}

/* ---- reserved memory regions (the DMAR's RMRRs) ----
   Memory firmware says a device goes on reaching by DMA whoever drives it:
   Intel graphics' stolen memory and GTT, a USB controller's legacy
   buffers. A gated device's domain maps each identity (iova = address)
   while it is attached (dev/vfio.c), as Linux does for graphics.
   intel_iommu=rmrr:BB:DD.F@BASE+SIZE adds one the firmware left out (and
   is how one is tried in QEMU, whose DMAR has none). */
#define NRMRR 8
#define RMRR_DEVS 8
static struct rmrr {
    uint64_t base, limit;               /* limit: the last byte */
    uint16_t sid[RMRR_DEVS];            /* bus << 8 | dev << 3 | fn */
    int nsid;
} rmrrs[NRMRR];
static int nrmrr;

static long hexnum(const char **s)
{
    const char *p = *s;
    long v = 0;
    int n = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
        p += 2;
    for (;; p++, n++) {
        int c = *p, d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                        c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            break;
        v = v * 16 + d;
    }
    *s = p;
    return n ? v : -1;
}

/* "BB:DD.F@BASE+SIZE" (hex) */
static int rmrr_param(const char *s)
{
    long bus = hexnum(&s), dev, fn, base, size;
    if (bus < 0 || *s++ != ':' || (dev = hexnum(&s)) < 0 || *s++ != '.' || (fn = hexnum(&s)) < 0 ||
        *s++ != '@' || (base = hexnum(&s)) < 0 || *s++ != '+' || (size = hexnum(&s)) <= 0 || *s ||
        bus > 255 || dev > 31 || fn > 7 || ((base | size) & 0xFFF) || nrmrr == NRMRR)
        return -1;
    struct rmrr *r = &rmrrs[nrmrr++];
    r->base = (uint64_t)base;
    r->limit = (uint64_t)base + (uint64_t)size - 1;
    r->sid[0] = (uint16_t)(bus << 8 | dev << 3 | fn);
    r->nsid = 1;
    return 0;
}

int iommu_param(const char *s)
{
    if (strcmp(s, "off") == 0)
        disabled = 1;
    else if (strncmp(s, "rmrr:", 5) == 0)
        return rmrr_param(s + 5);
    else if (strcmp(s, "on") != 0)
        return -1;
    return 0;
}

int iommu_rmrr(const struct pci_dev *p, int n, uint64_t *base, uint64_t *limit)
{
    uint16_t sid = (uint16_t)(p->bus << 8 | p->dev << 3 | p->fn);
    for (int i = 0; i < nrmrr; i++)
        for (int k = 0; k < rmrrs[i].nsid; k++)
            if (rmrrs[i].sid[k] == sid && n-- == 0) {
                *base = rmrrs[i].base;
                *limit = rmrrs[i].limit;
                return 0;
            }
    return -1;
}

/* a device scope's requester id: from its start bus down the bridges on
   its path (each hop's secondary bus), -1 when a bridge is not there */
static int scope_sid(const uint8_t *s)
{
    int n = (s[1] - 6) / 2, bus = s[5];
    const uint8_t *path = s + 6;
    for (int h = 0; h < n - 1; h++) {
        struct pci_dev b = { (uint8_t)bus, path[2 * h], path[2 * h + 1], 0, 0, 0 };
        uint32_t id = pci_read32(&b, 0);
        if ((id & 0xFFFF) == 0xFFFF)
            return -1;
        bus = pci_read32(&b, 0x18) >> 8 & 0xFF;
    }
    return n < 1 ? -1 : bus << 8 | path[2 * (n - 1)] << 3 | path[2 * (n - 1) + 1];
}

static void rmrr_found(const uint8_t *p, uint16_t len)
{
    if (len < 24 || nrmrr == NRMRR)
        return;
    struct rmrr *r = &rmrrs[nrmrr];
    uint16_t seg;
    memcpy(&seg, p + 6, 2);
    memcpy(&r->base, p + 8, 8);
    memcpy(&r->limit, p + 16, 8);
    if (seg || r->limit < r->base)
        return;
    r->nsid = 0;
    for (const uint8_t *s = p + 24; s + 6 <= p + len && s[1] >= 8 && s + s[1] <= p + len; s += s[1]) {
        int sid = s[0] == 1 ? scope_sid(s) : -1;    /* (endpoints: graphics and USB are) */
        if (sid >= 0 && r->nsid < RMRR_DEVS)
            r->sid[r->nsid++] = (uint16_t)sid;
    }
    if (r->nsid) {
        kprintf("rainyday: iommu: RMRR %#lx-%#lx for %d device(s)\n", (unsigned long)r->base,
                (unsigned long)r->limit, r->nsid);
        nrmrr++;
    }
}

int iommu_present(void)
{
    return on;
}

/* (taken as so: the DMAR's scopes, which may leave a device out, are not looked at) */
int iommu_covers(const struct pci_dev *p)
{
    (void)p;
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
    wait_status(u, bit, bit == GCMD_WBF ? 0 : set);    /* (each status bit is its command's) */
}

/* compatibility-format interrupts let through (1) or blocked (0). Not
   waited for: its status bit need not follow (QEMU's never does). */
static void cfi(struct unit *u, int on)
{
    uint32_t st = rd32(u, R_GSTS) & GSTS_KEEP;
    wr32(u, R_GCMD, on ? st | GCMD_CFI : st & ~GCMD_CFI);
}

/* ---- queued invalidation ---- */

/* power off or restart, the devices' bus mastering off already: the
   firmware gets the machine as it left it (some hang on a restart with
   translation on, Linux turns it off too) */
void iommu_shutdown(void)
{
    if (!on)
        return;
    for (int i = 0; i < nunits; i++)
        if (rd32(&units[i], R_GSTS) & GCMD_TE)
            command(&units[i], GCMD_TE, 0);
    on = 0;
}

/* one descriptor, then a wait whose status write says it is done */
static void qi_submit(struct unit *u, uint64_t lo, uint64_t hi)
{
    volatile uint32_t *status = P2V(wait_frame);
    uint64_t *q = P2V(u->iq);
    *status = 0;
    unsigned t = u->iq_tail;
    q[2 * t] = lo;
    q[2 * t + 1] = hi;
    t = (t + 1) % 256;
    q[2 * t] = 5 | 1u << 5 | 1u << 6 | (uint64_t)1 << 32;   /* wait: write 1 to status, fence */
    q[2 * t + 1] = wait_frame;
    t = (t + 1) % 256;
    flush_lines(q, PAGE_SIZE);
    u->iq_tail = t;
    wr64(u, R_IQT, (uint64_t)t << 4);
    for (int i = 0; i < 100000000 && *status != 1; i++)
        __asm__ volatile ("pause" : : : "memory");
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
        if (u->iq) {                    /* the queue: context cache, then IOTLB, both global */
            qi_submit(u, 1 | 1u << 4, 0);
            qi_submit(u, 2 | 1u << 4 | 1u << 6 | 1u << 7, 0);
            continue;
        }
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
            unsigned reason = (unsigned)((hi >> 32) & 0xFF);
            if (reason >= 0x20 && reason < 0x30)        /* interrupt remapping's */
                kprintf("rainyday: iommu: blocked an interrupt from 0000:%02x:%02x.%d (reason %#x%s)\n",
                        sid >> 8, (sid >> 3) & 31, sid & 7, reason,
                        reason == 0x25 ? ": compatibility format" : reason == 0x26 ? ": not its requester id" : "");
            else
            kprintf("rainyday: iommu: blocked a DMA %s by 0000:%02x:%02x.%d at %#llx (reason %u)\n",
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
   on every bus that has a device; the ones kept for the gate: absent.
   A requester id a bridge puts on a gated device's DMA (its alias) stays
   pass-through, as other devices behind that bridge send with it too: such
   a device shares its isolation group (dev/pci.c), and the gate gives it
   only to a trusted driver, as without an IOMMU (dev/vfio.c). */
#define KEPT_MAX 64                     /* (more than the gate takes, NGATE: none past it untranslated) */
static void pass_through_all(void)
{
    uint16_t kept[KEPT_MAX];            /* bus << 8 | devfn */
    int nkept = 0;
    struct pci_dev d;
    while (nkept < KEPT_MAX && pci_find_reserved(nkept, &d) == 0) {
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
    int id = id_take();
    if (id < 0) {
        frame_free(d->root);
        kfree(d);
        return 0;
    }
    d->id = (uint16_t)id;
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
    iommu_flush();                      /* (nothing cached under its id when the id is taken again) */
    ids_used[d->id / 8] &= (uint8_t)~(1 << (d->id % 8));
    kfree(d);
}

/* for the invariants unit (mm/invariants.c): each page d maps */
static void each_level(uint64_t pa, int l, void (*leaf)(uint64_t pa, void *arg), void *arg)
{
    uint64_t *t = table(pa);
    for (int i = 0; i < 512; i++) {
        if (!(t[i] & (SL_R | SL_W)))
            continue;
        if (l > 1)
            each_level(t[i] & ADDR_MASK, l - 1, leaf, arg);
        else
            leaf(t[i] & ADDR_MASK, arg);
    }
}

void iommu_domain_each(struct iommu_domain *d, void (*leaf)(uint64_t pa, void *arg), void *arg)
{
    if (d)
        each_level(d->root, levels, leaf, arg);
}

/* what p's DMA goes through now: 0 blocked (no context), 1 domain d's
   tables (*d_is: d's), 2 untranslated, -1 something else */
int iommu_context_is(const struct pci_dev *p, const struct iommu_domain *d)
{
    if (!on)
        return 2;
    if (!ctx_table[p->bus])
        return 0;
    const uint64_t *c = table(ctx_table[p->bus]) + 2 * (p->dev << 3 | p->fn);
    if (!(c[0] & 1))
        return 0;
    if ((c[0] >> 2 & 3) == 2)
        return 2;
    return d && (c[0] & ADDR_MASK) == d->root && (c[1] >> 8 & 0xFFFF) == d->id ? 1 : -1;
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

/* a device the gate gave back, never owned: through untranslated again,
   as the kernel's devices are (pass_through_all) */
void iommu_pass(const struct pci_dev *p)
{
    if (!on)
        return;
    set_context(p->bus, (uint8_t)(p->dev << 3 | p->fn), 2 << 2 | 1, (uint64_t)agaw | 1 << 8);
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

/* the units in the DMAR table (once), and the I/O APICs in their scopes */
static int find_units(void)
{
    const struct dmar_head *t = acpi.dmar;
    if (found)
        return nunits;
    found = 1;
    if (!t || disabled || !pci_present())
        return 0;
    const uint8_t *p = (const uint8_t *)t + sizeof *t, *end = (const uint8_t *)t + t->length;
    while (p + 4 <= end && nunits < NUNIT) {
        const struct drhd *h = (const struct drhd *)p;
        if (h->length < 4)
            break;
        if (h->type == 0 && h->segment == 0) {          /* a remapping unit, segment 0 */
            struct unit *u = &units[nunits];
            if (!(u->regs = ioremap(h->base, 0x1000)))
                return nunits = 0;
            u->cap = rd64(u, R_CAP);
            u->ecap = rd64(u, R_ECAP);
            u->all = h->flags & 1;
            nunits++;
            /* device scopes: type, length, -, enumeration id, start bus, then (dev, fn) pairs */
            for (const uint8_t *s = p + sizeof *h; s + 6 <= p + h->length && s[1] >= 6; s += s[1])
                if (s[0] == 3 && nioapic_sid < NIOAPIC) {       /* an I/O APIC */
                    const uint8_t *path = s + s[1] - 2;         /* (its last hop) */
                    ioapic_ids[nioapic_sid] = s[4];
                    ioapic_sids[nioapic_sid++] = (uint16_t)((s[1] == 8 ? s[5] : 0) << 8 | path[0] << 3 | path[1]);
                }
        } else if (h->type == 1)
            rmrr_found(p, h->length);   /* reserved memory a device goes on using */
        p += h->length;
    }
    return nunits;
}

static int fault_vec = -1;

/* faults reported to the boot CPU, logged (once, for all units) */
static void faults_on(void)
{
    if (fault_vec >= 0 || (fault_vec = msi_alloc(fault_irq)) < 0)
        return;
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        uint64_t ma;
        uint32_t md;
        pci_msi_message(0, fault_vec, &ma, &md);    /* (the IOMMU's own: not remapped) */
        wr32(u, R_FEDATA, md);
        wr32(u, R_FEADDR, (uint32_t)ma);
        wr32(u, R_FEUADDR, (uint32_t)(ma >> 32));
        wr32(u, R_FECTL, 0);            /* unmasked */
    }
}

/* ---- interrupt remapping ---- */

/* entry vec: to local APIC dest, edge or level, from requester sid (-1: anyone) */
static void irte_set(int vec, uint32_t dest, int level, int sid)
{
    uint64_t *e = (uint64_t *)P2V(irt) + 2 * vec;
    e[0] = 0;
    flush_lines(e, 16);
    e[1] = sid < 0 ? 0 : (uint64_t)(uint16_t)sid | 1ULL << 18;  /* SVT 1: all 16 bits of the requester id */
    e[0] = 1 | (level ? 1u << 4 : 0) | (uint64_t)vec << 16 | (uint64_t)(dest & 0xFF) << 40;
    flush_lines(e, 16);
    for (int i = 0; i < nunits; i++)
        qi_submit(&units[i], 4, 0);     /* the interrupt entry cache: global */
}

void iommu_irq_free(int vec)
{
    if (!ir || vec < 0 || vec > 255)
        return;
    uint64_t *e = (uint64_t *)P2V(irt) + 2 * vec;
    e[0] = e[1] = 0;                    /* not present: the source's messages refused */
    flush_lines(e, 16);
    for (int i = 0; i < nunits; i++)
        qi_submit(&units[i], 4, 0);
}

int iommu_irq_msi(int vec, int sid, uint64_t *address, uint32_t *data)
{
    if (!ir || vec < 0 || vec > 255)
        return -1;
    irte_set(vec, apic_id(), 0, sid);    /* (this CPU, as without remapping) */
    /* remappable: handle in bits 19:5 (and 2), format bit 4, no subhandle */
    *address = 0xFEE00000u | (uint32_t)vec << 5 | 1u << 4;
    *data = 0;
    return 0;
}

int iommu_irq_ioapic(int ioapic_id, uint32_t *lo, uint32_t *hi)
{
    if (!ir)
        return -1;
    int vec = (int)(*lo & 0xFF), sid = -1;
    for (int i = 0; i < nioapic_sid; i++)
        if (ioapic_ids[i] == ioapic_id)
            sid = ioapic_sids[i];
    if (sid < 0)
        return -1;                      /* (not remapped: iommu_irq_init knew them all) */
    irte_set(vec, *hi >> 24, (*lo >> 15) & 1, sid);
    /* remappable: format bit 48, handle in 63:49 (and 11); the vector stays for EOIs */
    *hi = 1u << 16 | (uint32_t)vec << 17;
    *lo &= 0xFF | 1u << 13 | 1u << 15 | 1u << 16;
    return 0;
}

int iommu_irq_remapped(void)
{
    return ir;
}

void iommu_open(void) {}

void iommu_irq_init(void)
{
    if (!find_units())
        return;
    for (int i = 0; i < nunits; i++)
        if (!(units[i].ecap & (1 << 3)) || !(units[i].ecap & (1 << 1)))
            return;                     /* (IR and QI, every unit) */
    /* every I/O APIC named in the DMAR, or no remapping: an entry for one
       it does not name could not check its source, and any device could
       raise that line (as Linux: remapping off; ticket 0033) */
    for (int n = 0; n < acpi.nioapic; n++) {
        int known = 0;
        for (int i = 0; i < nioapic_sid; i++)
            known |= ioapic_ids[i] == acpi.ioapic_id[n];
        if (!known) {
            kprintf("rainyday: iommu: I/O APIC %d not in the DMAR: interrupt remapping left off\n", acpi.ioapic_id[n]);
            return;
        }
    }
    if (!(irt = frame_alloc()) || !(wait_frame = frame_alloc()))
        return;
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        if (rd32(u, R_GSTS) & GCMD_IRE)         /* (left on by the firmware) */
            command(u, GCMD_IRE, 0);
        if (!(rd32(u, R_GSTS) & GCMD_QIE)) {
            if (!(u->iq = frame_alloc()))
                return;
            u->iq_tail = 0;
            wr64(u, R_IQT, 0);
            wr64(u, R_IQA, u->iq);              /* 256 descriptors of 128 bits */
            command(u, GCMD_QIE, 1);
        }
        wr64(u, R_IRTA, irt | 7);               /* 2^(7+1) entries, xAPIC ids */
        command(u, GCMD_SIRTP, 1);
        qi_submit(u, 4, 0);
    }
    faults_on();
    /* on, with compatibility format still let through while the kernel's
       own sources move over; then that is closed */
    for (int i = 0; i < nunits; i++) {
        cfi(&units[i], 1);
        command(&units[i], GCMD_IRE, 1);
    }
    ir = 1;
    apic_remap_ioapics();
    for (int i = 0; i < nunits; i++)
        cfi(&units[i], 0);
    kprintf("rainyday: iommu: interrupt remapping on (%d I/O APIC%s known)\n", nioapic_sid, nioapic_sid == 1 ? "" : "s");
}

/* after suspend to RAM: the units reset, their tables still in memory.
   As Linux's (init_iommu_hw): whatever the firmware left on off; the
   invalidation queue, the interrupt remapping table, fault reporting, the
   root table, everything cached flushed, translation on, then remapping
   (before the I/O APICs' and the devices' MSI entries come back: they are
   handles into that table) */
void iommu_resume(void)
{
    if (!on && !ir)
        return;
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        uint32_t st = rd32(u, R_GSTS);
        if (st & GCMD_TE)
            command(u, GCMD_TE, 0);
        if (st & GCMD_IRE)
            command(u, GCMD_IRE, 0);
        if (u->iq) {
            if (st & GCMD_QIE)
                command(u, GCMD_QIE, 0);
            u->iq_tail = 0;
            wr64(u, R_IQT, 0);
            wr64(u, R_IQA, u->iq);
            command(u, GCMD_QIE, 1);
        }
        if (ir) {
            wr64(u, R_IRTA, irt | 7);
            command(u, GCMD_SIRTP, 1);
            qi_submit(u, 4, 0);
        }
        if (fault_vec >= 0) {
            uint64_t ma;
            uint32_t md;
            pci_msi_message(0, fault_vec, &ma, &md);
            wr32(u, R_FEDATA, md);
            wr32(u, R_FEADDR, (uint32_t)ma);
            wr32(u, R_FEUADDR, (uint32_t)(ma >> 32));
            wr32(u, R_FECTL, 0);
        }
        if (on) {
            wr64(u, R_RTADDR, root_table);
            command(u, GCMD_SRTP, 1);
        }
    }
    iommu_flush();
    for (int i = 0; i < nunits; i++) {
        if (on)
            command(&units[i], GCMD_TE, 1);
        if (ir) {
            cfi(&units[i], 0);
            command(&units[i], GCMD_IRE, 1);
        }
    }
}

void iommu_init(void)
{
    if (!find_units())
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
        kprintf("rainyday: iommu: VT-d without %s: not used\n", !levels ? "3- or 4-level tables" : "pass-through");
        return;
    }
    if (!(root_table = frame_alloc()))
        return;
    on = 1;                             /* (iommu_flush and set_context need it) */
    pci_groups_init();                  /* ACS on; what it can tell apart (the gate asks) */
    pass_through_all();
    flush_lines(table(root_table), PAGE_SIZE);
    faults_on();
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        if (rd32(u, R_GSTS) & GCMD_TE)  /* (left on by the firmware) */
            command(u, GCMD_TE, 0);
        wr64(u, R_RTADDR, root_table);
        command(u, GCMD_SRTP, 1);
    }
    iommu_flush();
    for (int i = 0; i < nunits; i++)
        command(&units[i], GCMD_TE, 1);
    kprintf("rainyday: iommu: VT-d, %d unit%s, %d-level tables; the kernel's devices pass through, gated ones are confined\n",
            nunits, nunits > 1 ? "s" : "", levels);
}

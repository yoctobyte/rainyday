/* Rainyday aarch64: ARM's SMMUv3, the IOMMU behind dev/iommu.h (ARM IHI 0070).
   A device's DMA comes with a stream's number (for a PCI function the tree's
   iommu-map tells which), and the stream table says what becomes of it:
   through as it is (the devices the kernel drives), refused (a device kept
   for the gate and not owned), or by a domain's page tables (a gated device
   and the memory its owner mapped): stage 1, the CPU's own format, 48 bits,
   4 KiB pages.

   The stream table has two levels. Every first-level entry names one shared
   second-level table, all "through", until a stream of its is changed: then
   it gets its own.

   A message interrupt is a write, and is translated as any other: each
   domain has the page of the interrupt controller's register for them at
   MSI_IOVA (where Linux has it, for the programs that know), which its owner
   can neither map nor unmap. Who sent a message is checked by the ITS
   (its.c), not here: with a GICv2m frame a gated device can raise any
   message interrupt, and the gate asks for a trusted owner (vfio.c). */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/pci.h"
#include "../../dev/iommu.h"
#include "../../dev/pci.h"
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../mm.h"
#include "arm64.h"

#define IDR0            0x0000          /* 1 stage 1, 3:2 table formats, 4 snoops, 25:24 stalls, 28:27 two levels */
#define IDR1            0x0004          /* 5:0 stream bits, 20:16, 25:21 the queues' largest, 30:29 fixed in place */
#define IDR5            0x0014          /* 2:0 output bits, 4 4 KiB pages */
#define CR0             0x0020          /* 0 on, 2 the event queue, 3 the command queue */
#define CR0ACK          0x0024
#define CR1             0x0028
#define CR2             0x002C
#define IRQ_CTRL        0x0050          /* 0 errors, 2 events */
#define IRQ_CTRLACK     0x0054
#define GERROR          0x0060
#define GERRORN         0x0064
#define GERROR_IRQ_CFG0 0x0068
#define STRTAB_BASE     0x0080
#define STRTAB_BASE_CFG 0x0088
#define CMDQ_BASE       0x0090
#define CMDQ_PROD       0x0098
#define CMDQ_CONS       0x009C
#define EVENTQ_BASE     0x00A0
#define EVENTQ_IRQ_CFG0 0x00B0
#define EVENTQ_PROD     0x100A8
#define EVENTQ_CONS     0x100AC
#define REGS            0x20000

#define ON      1u
#define EVENTQ  4u
#define CMDQ    8u

#define CMDQ_BITS   8                   /* a page each: 256 commands of 16 bytes, 128 events of 32 */
#define EVENTQ_BITS 7
#define CFGI_ALL    0x04
#define TLBI_ALL    0x30                /* (NSNH_ALL: every domain's) */
#define CMD_SYNC    0x46

#define SPLIT       8                   /* streams in a second-level table: 256 of 64 bytes */
#define L2_BYTES    (64UL << SPLIT)
#define MAX_SID     22                  /* bits */
#define STE_ABORT   1UL                 /* valid, and nothing goes through */
#define STE_PASS    (1UL | 4UL << 1)
#define STE_S1      (1UL | 5UL << 1)
#define STE_SHARE   (1UL << 44)         /* the second word: shared as the device says */

#define PTE_TABLE   3UL                 /* (a page, at the last level) */
#define PTE_EL0     (1UL << 6)
#define PTE_RO      (1UL << 7)
#define PTE_SH      (3UL << 8)
#define PTE_AF      (1UL << 10)
#define PTE_NG      (1UL << 11)
#define PTE_XN      (3UL << 53)
#define PTE_DEVICE  (1UL << 2)          /* attribute 1 */
#define ADDR_MASK   0x0000FFFFFFFFF000UL

#define MSI_IOVA    0x08000000UL
#define MSI_SIZE    0x00100000UL        /* (Linux keeps as much from its programs) */

#define NUNIT 4
static struct unit {
    volatile uint8_t *regs;
    int node, sid_bits, coherent, dead;
    int event_irq, error_irq;           /* 0: none */
    uint64_t l1_pa, pass_pa, cmdq_pa, eventq_pa;
    uint32_t prod, cons;                /* what to write next in the one, to read in the other */
} units[NUNIT];
static int nunits, on, off_wanted;
static uint32_t ips = 5;                /* the output addresses' size, as a CD has it: the least of all units' */

struct iommu_domain {
    uint64_t root, cd;                  /* its tables; a page with its context descriptor */
    int id;
};
static uint8_t ids_used[256 / 8] = { 1 };

int iommu_param(const char *s)
{
    if (strcmp(s, "off") != 0)
        return -1;
    off_wanted = 1;
    return 0;
}

int iommu_present(void) { return on; }
uint64_t iommu_iova_limit(void) { return 1UL << 48; }
void iommu_irq_init(void) { }
int iommu_irq_remapped(void) { return on && msi_checked(); }

/* (the IORT's reserved ranges are not read) */
int iommu_rmrr(const struct pci_dev *p, int n, uint64_t *base, uint64_t *limit)
{
    (void)p; (void)n; (void)base; (void)limit;
    return -1;
}

/* out to memory, for a unit that does not snoop */
static int snooped = 1;
static void seen(const void *p, uint64_t n)
{
    if (!snooped)
        dc_clean(p, n);
    dsb_sy();
}

static int wait_reg(struct unit *u, uint32_t r, uint32_t mask, uint32_t want)
{
    for (int i = 0; i < 10000000; i++) {
        if ((readl(u->regs + r) & mask) == want)
            return 0;
        __asm__ volatile ("yield");
    }
    return -1;
}

/* ---- commands ---- */

static void command(struct unit *u, uint64_t a, uint64_t b)
{
    uint64_t *q = (uint64_t *)P2V(u->cmdq_pa) + 2 * (u->prod & ((1u << CMDQ_BITS) - 1));
    q[0] = a;
    q[1] = b;
    seen(q, 16);
    u->prod = (u->prod + 1) & ((2u << CMDQ_BITS) - 1);
}

/* what, by every unit, and done when this returns */
static void all_do(uint64_t what, uint64_t arg)
{
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        if (u->dead)
            continue;
        command(u, what, arg);
        command(u, CMD_SYNC, 0);
        writel(u->prod, u->regs + CMDQ_PROD);
        if (wait_reg(u, CMDQ_CONS, (2u << CMDQ_BITS) - 1, u->prod) < 0) {
            u->dead = 1;
            kprintf("rainyday: iommu: the SMMU does not take commands (%#x): no device is given out any more\n",
                    readl(u->regs + CMDQ_CONS));
        }
    }
}

void iommu_flush(void)
{
    if (!on)
        return;
    dsb_sy();
    all_do(TLBI_ALL, 0);
}

static void config_flush(void)
{
    all_do(CFGI_ALL, 31);
}

/* ---- streams ---- */

/* the tree's iommu-map: functions from first on, how many, whose, from which stream */
#define NMAP 8
static struct { uint32_t first, count, sid; struct unit *u; } maps[NMAP];
static int nmap;

/* the place in maps of the function numbered rid (bus, device, function) */
static int map_of(uint32_t rid)
{
    for (int i = 0; i < nmap; i++)
        if (rid >= maps[i].first && rid - maps[i].first < maps[i].count)
            return i;
    return -1;
}

static int stream(const struct pci_dev *p, struct unit **u, uint32_t *sid)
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
        struct unit *u = 0;
        for (int k = 0; k < nunits; k++)
            if (units[k].node == node)
                u = &units[k];
        if (!u || !count || first > 0xFFFF)
            continue;
        if (count > 0x10000 - first)
            count = 0x10000 - first;
        if (((uint64_t)sid + count - 1) >> u->sid_bits)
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
    struct unit *u;
    uint32_t sid;
    return on && stream(p, &u, &sid) == 0;
}

static uint64_t *ste(struct unit *u, uint32_t sid)
{
    uint64_t *l1 = P2V(u->l1_pa);
    return (uint64_t *)P2V(l1[sid >> SPLIT] & ADDR_MASK) + 8 * (sid & ((1u << SPLIT) - 1));
}

static int set_stream(const struct pci_dev *p, uint64_t a, uint64_t b)
{
    struct unit *u;
    uint32_t sid;
    if (stream(p, &u, &sid) < 0)
        return -ENODEV;
    if (u->dead)
        return -EIO;
    uint64_t *l1 = (uint64_t *)P2V(u->l1_pa) + (sid >> SPLIT);
    if ((*l1 & ADDR_MASK) == u->pass_pa) {
        uint64_t pa = frames_alloc_contig(L2_BYTES / PAGE_SIZE, L2_BYTES);
        if (!pa)
            return -ENOMEM;
        memcpy(P2V(pa), P2V(u->pass_pa), L2_BYTES);
        seen(P2V(pa), L2_BYTES);
        *(volatile uint64_t *)l1 = pa | (SPLIT + 1);
        seen(l1, 8);
        config_flush();
    }
    volatile uint64_t *e = ste(u, sid);
    e[0] = STE_ABORT;                   /* (nothing passes while it changes) */
    seen((void *)e, 64);
    config_flush();
    if (a != STE_ABORT) {
        e[1] = b;
        seen((void *)e, 64);
        e[0] = a;
        seen((void *)e, 64);
        config_flush();
    }
    if (on)
        iommu_flush();
    return u->dead ? -EIO : 0;
}

int iommu_attach(struct iommu_domain *d, const struct pci_dev *p)
{
    /* one context; its descriptor and the tables read write-back, shared */
    return on ? set_stream(p, STE_S1 | d->cd, 1UL << 2 | 1UL << 4 | 3UL << 6 | STE_SHARE) : -ENODEV;
}

void iommu_detach(const struct pci_dev *p)
{
    if (on && set_stream(p, STE_ABORT, 0) < 0)
        kprintf("rainyday: iommu: %02x:%02x.%x could not be blocked\n", p->bus, p->dev, p->fn);
}

void iommu_pass(const struct pci_dev *p)
{
    if (on)
        set_stream(p, STE_PASS, STE_SHARE);
}

int iommu_context_is(const struct pci_dev *p, const struct iommu_domain *d)
{
    struct unit *u;
    uint32_t sid;
    if (!on)
        return 2;
    if (stream(p, &u, &sid) < 0)
        return -1;
    uint64_t e = ste(u, sid)[0];
    return e == STE_ABORT ? 0 : e == STE_PASS ? 2 : d && e == (STE_S1 | d->cd) ? 1 : -1;
}

/* a message's address as p must write it */
void iommu_msi_address(const struct pci_dev *p, uint64_t *address)
{
    struct unit *u;
    uint32_t sid;
    if (on && stream(p, &u, &sid) == 0 && (ste(u, sid)[0] & 0xF) == STE_S1)
        *address = MSI_IOVA + (*address & (PAGE_SIZE - 1));
}

/* ---- domains ---- */

static uint64_t *walk(struct iommu_domain *d, uint64_t iova, int make)
{
    uint64_t pa = d->root;
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t *e = (uint64_t *)P2V(pa) + (iova >> shift & 511);
        if (!(*e & 1)) {
            uint64_t n = make ? frame_alloc() : 0;
            if (!n)
                return 0;
            seen(P2V(n), PAGE_SIZE);
            *e = n | PTE_TABLE;
            seen(e, 8);
        }
        pa = *e & ADDR_MASK;
    }
    return (uint64_t *)P2V(pa) + (iova >> 12 & 511);
}

static int kept_iova(uint64_t iova) { return iova - MSI_IOVA < MSI_SIZE; }

static int map(struct iommu_domain *d, uint64_t iova, uint64_t pa, uint64_t bits)
{
    uint64_t *e = walk(d, iova, 1);
    if (!e)
        return -ENOMEM;
    if (*e & 1)
        return -EEXIST;
    *e = pa | PTE_TABLE | PTE_EL0 | PTE_AF | PTE_NG | PTE_XN | bits;
    seen(e, 8);
    return 0;
}

int iommu_map(struct iommu_domain *d, uint64_t iova, uint64_t pa, int flags)
{
    if ((iova | pa) & (PAGE_SIZE - 1) || iova >= iommu_iova_limit() || kept_iova(iova))
        return -EINVAL;
    return map(d, iova, pa, PTE_SH | (flags & IOMMU_WRITE ? 0 : PTE_RO));
}

uint64_t iommu_unmap(struct iommu_domain *d, uint64_t iova)
{
    uint64_t *e = kept_iova(iova) ? 0 : walk(d, iova, 0);
    if (!e || !(*e & 1))
        return 0;
    uint64_t pa = *e & ADDR_MASK;
    *e = 0;
    seen(e, 8);
    return pa;
}

/* each page of the owner's; gone: the tables go too */
static void each(uint64_t pa, int shift, uint64_t iova, void (*leaf)(uint64_t pa, void *arg), void *arg, int gone)
{
    uint64_t *t = P2V(pa);
    for (uint64_t i = 0; i < 512; i++) {
        uint64_t at = iova + (i << shift);
        if (!(t[i] & 1))
            continue;
        if (shift > 12)
            each(t[i] & ADDR_MASK, shift - 9, at, leaf, arg, gone);
        else if (!kept_iova(at))
            leaf(t[i] & ADDR_MASK, arg);
    }
    if (gone)
        frame_free(pa);
}

void iommu_domain_each(struct iommu_domain *d, void (*leaf)(uint64_t pa, void *arg), void *arg)
{
    if (d)
        each(d->root, 39, 0, leaf, arg, 0);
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
    each(d->root, 39, 0, give, &leaf, 1);
    frame_free(d->cd);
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
    d->id = id;
    d->root = frame_alloc();
    d->cd = frame_alloc();
    ids_used[id / 8] |= (uint8_t)(1 << id % 8);
    uint64_t door = msi_doorbell();
    void (*none)(uint64_t) = 0;
    if (!d->root || !d->cd || (door && map(d, MSI_IOVA, PAGE_ROUND_DOWN(door), PTE_DEVICE) < 0)) {
        if (d->root)
            each(d->root, 39, 0, give, &none, 1);
        if (d->cd)
            frame_free(d->cd);
        ids_used[id / 8] &= (uint8_t)~(1 << id % 8);
        kfree(d);
        return 0;
    }
    /* 48 bits by TTB0, nothing by TTB1; a fault ends the access and is told (R, A) */
    uint64_t *cd = P2V(d->cd);
    cd[1] = d->root;
    cd[3] = 0x04FF;                     /* attribute 0: write-back; 1: a device's */
    cd[0] = 16 | 1UL << 8 | 1UL << 10 | 3UL << 12 | 1UL << 30 | 1UL << 31 | (uint64_t)ips << 32 | 1UL << 41 | 1UL << 45 |
            1UL << 46 | 1UL << 47 | (uint64_t)id << 48;
    seen(cd, 64);
    seen(P2V(d->root), PAGE_SIZE);
    return d;
}

/* ---- what it reports ---- */

static void event_irq(void *arg)
{
    struct unit *u = arg;
    uint32_t prod = readl(u->regs + EVENTQ_PROD), mask = (2u << EVENTQ_BITS) - 1;
    int said = 0, same = 0;
    uint64_t last[2] = { 0, 0 };
    for (; ((u->cons ^ prod) & mask) != 0; u->cons = (u->cons + 1) & mask) {
        uint64_t *e = (uint64_t *)P2V(u->eventq_pa) + 4 * (u->cons & (mask >> 1));
        if (!snooped)
            dc_drop(e, 32);
        uint32_t kind = e[0] & 0xFF, sid = (uint32_t)(e[0] >> 32);
        if (e[0] == last[0] && (e[2] & ~0xFFFULL) == last[1]) {
            same++;                     /* (a page's worth of small writes is as many events) */
            continue;
        }
        last[0] = e[0];
        last[1] = e[2] & ~0xFFFULL;
        if (said++ >= 8)                /* (a device that goes on and on) */
            continue;
        if (kind >= 0x10 && kind <= 0x13)
            kprintf("rainyday: iommu: blocked a DMA %s by stream %#x (0000:%02x:%02x.%d) at %#llx (event %#x)\n",
                    e[1] >> 35 & 1 ? "read" : "write", sid, sid >> 8 & 0xFF, sid >> 3 & 31, sid & 7,
                    (unsigned long long)(e[2] & ~0xFFFULL), kind);
        else
            kprintf("rainyday: iommu: event %#x, stream %#x\n", kind, sid);
    }
    if (said > 8)
        kprintf("rainyday: iommu: and %d more\n", said - 8 + same);
    writel(u->cons | (prod & 1u << 31), u->regs + EVENTQ_CONS);
}

static void error_irq(void *arg)
{
    struct unit *u = arg;
    uint32_t e = readl(u->regs + GERROR), was = readl(u->regs + GERRORN);
    if (e == was)
        return;
    if ((e ^ was) & ~4u)                /* (4: more events than the queue takes) */
        kprintf("rainyday: iommu: the SMMU reports an error (%#x)\n", e ^ was);
    writel(e, u->regs + GERRORN);
}

static int irq_named(int node, const char *name)
{
    int n, level, irq = -1;
    const char *s = fdt_prop(node, "interrupt-names", &n);
    for (int at = 0, i = 0; s && at < n; at += (int)strlen(s + at) + 1, i++)
        if (strcmp(s + at, name) == 0)
            irq = fdt_irq(node, i, &level);
    return irq > 0 ? irq : 0;
}

/* ---- on and off ---- */

static int cr0(struct unit *u, uint32_t v)
{
    writel(v, u->regs + CR0);
    return wait_reg(u, CR0ACK, ON | EVENTQ | CMDQ, v);
}

/* from any state: off, then with these tables on */
static int start(struct unit *u)
{
    if (cr0(u, 0) < 0)
        return -1;
    writel(0, u->regs + IRQ_CTRL);
    wait_reg(u, IRQ_CTRLACK, 7, 0);
    writel(3u << 10 | 1u << 8 | 1u << 6 | 3u << 4 | 1u << 2 | 1u, u->regs + CR1);    /* the tables and queues: write-back, shared */
    writel(2, u->regs + CR2);           /* (a stream out of the table is told of) */
    writeq(1UL << 62 | u->l1_pa, u->regs + STRTAB_BASE);
    writel(1u << 16 | SPLIT << 6 | (uint32_t)u->sid_bits, u->regs + STRTAB_BASE_CFG);
    writeq(1UL << 62 | u->cmdq_pa | CMDQ_BITS, u->regs + CMDQ_BASE);
    writel(0, u->regs + CMDQ_PROD);
    writel(0, u->regs + CMDQ_CONS);
    writeq(1UL << 62 | u->eventq_pa | EVENTQ_BITS, u->regs + EVENTQ_BASE);
    writel(0, u->regs + EVENTQ_PROD);
    writel(0, u->regs + EVENTQ_CONS);
    u->prod = u->cons = 0;
    u->dead = 0;
    writel(readl(u->regs + GERROR), u->regs + GERRORN);
    writeq(0, u->regs + GERROR_IRQ_CFG0);       /* (lines, not messages) */
    writeq(0, u->regs + EVENTQ_IRQ_CFG0);
    return cr0(u, CMDQ) < 0 || cr0(u, CMDQ | EVENTQ) < 0 ? -1 : 0;
}

static int all_on(void)
{
    for (int i = 0; i < nunits; i++)
        if (start(&units[i]) < 0)
            return -1;
    config_flush();
    all_do(TLBI_ALL, 0);
    for (int i = 0; i < nunits; i++) {
        struct unit *u = &units[i];
        writel((u->error_irq ? 1u : 0) | (u->event_irq ? 4u : 0), u->regs + IRQ_CTRL);
        if (u->dead || cr0(u, ON | CMDQ | EVENTQ) < 0)
            return -1;
    }
    return 0;
}

void iommu_shutdown(void)
{
    for (int i = 0; on && i < nunits; i++)
        cr0(&units[i], 0);
}

void iommu_resume(void)
{
    if (on && all_on() < 0)
        kprintf("rainyday: iommu: the SMMU did not come back: no device is given out any more\n");
}

/* a unit this can drive, its tables made; -1: not */
static int unit_new(int node)
{
    struct unit *u = &units[nunits];
    uint64_t at, size;
    if (fdt_reg(node, 0, &at, &size) < 0 || !(u->regs = ioremap(at, REGS)))
        return -1;
    uint32_t i0 = readl(u->regs + IDR0), i1 = readl(u->regs + IDR1), i5 = readl(u->regs + IDR5);
    const char *no = !(i0 & 2) || !(i0 & 8) ? "stage 1 tables of 64 bits" : !(i5 & 16) ? "4 KiB pages" :
                     !(i0 >> 27 & 3) ? "two-level stream tables" : (i0 >> 24 & 3) == 2 ? "faults that end" :
                     (i1 >> 29 & 3) ? "tables in memory" : (i1 & 63) < SPLIT || (i1 & 63) > MAX_SID ? "8 to 22 bits of stream" :
                     (i1 >> 21 & 31) < CMDQ_BITS || (i1 >> 16 & 31) < EVENTQ_BITS ? "queues of a page" : 0;
    if (no) {
        kprintf("rainyday: iommu: an SMMUv3 without %s: not used\n", no);
        return -1;
    }
    u->node = node;
    u->sid_bits = (int)(i1 & 63);
    if (!(i0 & 16))
        snooped = 0;
    if ((i5 & 7) < ips)
        ips = i5 & 7;
    uint64_t n = 1UL << (u->sid_bits - SPLIT), bytes = n * 8 < PAGE_SIZE ? PAGE_SIZE : n * 8;
    u->l1_pa = frames_alloc_contig(bytes / PAGE_SIZE, bytes);
    u->pass_pa = frames_alloc_contig(L2_BYTES / PAGE_SIZE, L2_BYTES);
    u->cmdq_pa = frame_alloc();
    u->eventq_pa = frame_alloc();
    if (!u->l1_pa || !u->pass_pa || !u->cmdq_pa || !u->eventq_pa)
        return -1;
    uint64_t *l1 = P2V(u->l1_pa), *l2 = P2V(u->pass_pa);
    memset(l1, 0, bytes);
    memset(l2, 0, L2_BYTES);
    for (int i = 0; i < 1 << SPLIT; i++) {
        l2[8 * i] = STE_PASS;
        l2[8 * i + 1] = STE_SHARE;
    }
    for (uint64_t i = 0; i < n; i++)
        l1[i] = u->pass_pa | (SPLIT + 1);
    if (!snooped) {
        dc_clean(l1, bytes);
        dc_clean(l2, L2_BYTES);
        dc_clean(P2V(u->cmdq_pa), PAGE_SIZE);
        dc_clean(P2V(u->eventq_pa), PAGE_SIZE);
    }
    u->event_irq = irq_named(node, "eventq");
    u->error_irq = irq_named(node, "gerror");
    nunits++;
    return 0;
}

void iommu_init(void)
{
    if (off_wanted)
        return;
    for (int n = -1; nunits < NUNIT && (n = fdt_find(n < 0 ? 0 : n, "arm,smmu-v3")) >= 0; )
        if (unit_new(n) < 0)
            return;
    if (!nunits)
        return;
    if (maps_read() < 0) {
        kprintf("rainyday: iommu: an SMMUv3, but PCI does not go through it: not used\n");
        return;
    }
    if (all_on() < 0) {
        kprintf("rainyday: iommu: the SMMUv3 did not start\n");
        for (int i = 0; i < nunits; i++)
            cr0(&units[i], 0);
        return;
    }
    on = 1;
    pci_groups_init();                  /* ACS on; what it can tell apart (the gate asks) */
    struct pci_dev d;
    for (int i = 0; pci_find_reserved(i, &d) == 0; i++)
        if (iommu_covers(&d))
            iommu_detach(&d);
    for (int i = 0; i < nunits; i++) {
        if (units[i].event_irq) {
            irq_edge(units[i].event_irq);
            irq_register_arg(units[i].event_irq, event_irq, &units[i]);
        }
        if (units[i].error_irq) {
            irq_edge(units[i].error_irq);
            irq_register_arg(units[i].error_irq, error_irq, &units[i]);
        }
    }
    kprintf("rainyday: iommu: SMMUv3, %d unit%s; the kernel's devices pass through, gated ones are confined\n", nunits,
            nunits > 1 ? "s" : "");
}

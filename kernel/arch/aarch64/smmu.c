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

   Domains, their page tables and which function is which stream:
   arch/common/iommu.c. Who sent a message interrupt is checked by the ITS
   (its.c), not here: with a GICv2m frame a gated device can raise any
   of them, and the gate asks for a trusted owner (vfio.c). */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "../../errno.h"
#include "../common/iommu.h"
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
#define ADDR_MASK   0x0000FFFFFFFFF000UL

static struct iommu_unit {
    volatile uint8_t *regs;
    int node, sid_bits, coherent, dead;
    int event_irq, error_irq;           /* 0: none */
    uint64_t l1_pa, pass_pa, cmdq_pa, eventq_pa;
    uint32_t prod, cons;                /* what to write next in the one, to read in the other */
} units[IOMMU_UNITS];
static int nunits;
static uint32_t ips = 5;                /* the output addresses' size, as a CD has it: the least of all units' */

/* out to memory, for a unit that does not snoop */
static int snooped = 1;
void iommu_hw_seen(const void *p, uint64_t n)
{
    if (!snooped)
        dc_clean(p, n);
    dsb_sy();
}

static int wait_reg(struct iommu_unit *u, uint32_t r, uint32_t mask, uint32_t want)
{
    for (int i = 0; i < 10000000; i++) {
        if ((readl(u->regs + r) & mask) == want)
            return 0;
        __asm__ volatile ("yield");
    }
    return -1;
}

/* ---- commands ---- */

static void command(struct iommu_unit *u, uint64_t a, uint64_t b)
{
    uint64_t *q = (uint64_t *)P2V(u->cmdq_pa) + 2 * (u->prod & ((1u << CMDQ_BITS) - 1));
    q[0] = a;
    q[1] = b;
    iommu_hw_seen(q, 16);
    u->prod = (u->prod + 1) & ((2u << CMDQ_BITS) - 1);
}

/* what, by every unit, and done when this returns */
static void all_do(uint64_t what, uint64_t arg)
{
    for (int i = 0; i < nunits; i++) {
        struct iommu_unit *u = &units[i];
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

void iommu_hw_flush(void)
{
    dsb_sy();
    all_do(TLBI_ALL, 0);
}

static void config_flush(void)
{
    all_do(CFGI_ALL, 31);
}

/* ---- streams ---- */

static uint64_t *ste(struct iommu_unit *u, uint32_t sid)
{
    uint64_t *l1 = P2V(u->l1_pa);
    return (uint64_t *)P2V(l1[sid >> SPLIT] & ADDR_MASK) + 8 * (sid & ((1u << SPLIT) - 1));
}

int iommu_hw_set(struct iommu_unit *u, uint32_t sid, int what, const struct iommu_domain *d)
{
    /* a domain's: one context; its descriptor and the tables read write-back, shared */
    uint64_t a = what == IOMMU_PASS ? STE_PASS : what == IOMMU_DOMAIN ? STE_S1 | d->hw : STE_ABORT;
    uint64_t b = what == IOMMU_DOMAIN ? 1UL << 2 | 1UL << 4 | 3UL << 6 | STE_SHARE : STE_SHARE;
    if (u->dead)
        return -EIO;
    uint64_t *l1 = (uint64_t *)P2V(u->l1_pa) + (sid >> SPLIT);
    if ((*l1 & ADDR_MASK) == u->pass_pa) {
        uint64_t pa = frames_alloc_contig(L2_BYTES / PAGE_SIZE, L2_BYTES);
        if (!pa)
            return -ENOMEM;
        memcpy(P2V(pa), P2V(u->pass_pa), L2_BYTES);
        iommu_hw_seen(P2V(pa), L2_BYTES);
        *(volatile uint64_t *)l1 = pa | (SPLIT + 1);
        iommu_hw_seen(l1, 8);
        config_flush();
    }
    volatile uint64_t *e = ste(u, sid);
    e[0] = STE_ABORT;                   /* (nothing passes while it changes) */
    iommu_hw_seen((void *)e, 64);
    config_flush();
    if (a != STE_ABORT) {
        e[1] = b;
        iommu_hw_seen((void *)e, 64);
        e[0] = a;
        iommu_hw_seen((void *)e, 64);
        config_flush();
    }
    all_do(TLBI_ALL, 0);
    return u->dead ? -EIO : 0;
}

int iommu_hw_is(struct iommu_unit *u, uint32_t sid, const struct iommu_domain *d)
{
    uint64_t e = ste(u, sid)[0];
    return e == STE_ABORT ? IOMMU_BLOCKED : e == STE_PASS ? IOMMU_PASS : !d || e == (STE_S1 | d->hw) ? IOMMU_DOMAIN : -1;
}

/* the domain's context descriptor, a page of its own: 48 bits by TTB0,
   nothing by TTB1; a fault ends the access and is told (R, A) */
int iommu_hw_domain(struct iommu_domain *d)
{
    if (!(d->hw = frame_alloc()))
        return -ENOMEM;
    uint64_t *cd = P2V(d->hw);
    cd[1] = d->root;
    cd[3] = 0x04FF;                     /* attribute 0: write-back; 1: a device's (asm/iopte.h) */
    cd[0] = 16 | 1UL << 8 | 1UL << 10 | 3UL << 12 | 1UL << 30 | 1UL << 31 | (uint64_t)ips << 32 | 1UL << 41 | 1UL << 45 |
            1UL << 46 | 1UL << 47 | (uint64_t)d->id << 48;
    iommu_hw_seen(cd, 64);
    return 0;
}

void iommu_hw_domain_gone(struct iommu_domain *d) { frame_free(d->hw); }

/* ---- what it reports ---- */

static void event_irq(void *arg)
{
    struct iommu_unit *u = arg;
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
    struct iommu_unit *u = arg;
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

static int cr0(struct iommu_unit *u, uint32_t v)
{
    writel(v, u->regs + CR0);
    return wait_reg(u, CR0ACK, ON | EVENTQ | CMDQ, v);
}

/* from any state: off, then with these tables on */
static int start(struct iommu_unit *u)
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

int iommu_hw_on(void)
{
    for (int i = 0; i < nunits; i++)
        if (start(&units[i]) < 0)
            return -1;
    config_flush();
    all_do(TLBI_ALL, 0);
    static int told;
    for (int i = 0; !told && i < nunits; i++) {
        if (units[i].event_irq) {
            irq_edge(units[i].event_irq);
            irq_register_arg(units[i].event_irq, event_irq, &units[i]);
        }
        if (units[i].error_irq) {
            irq_edge(units[i].error_irq);
            irq_register_arg(units[i].error_irq, error_irq, &units[i]);
        }
    }
    told = 1;
    for (int i = 0; i < nunits; i++) {
        struct iommu_unit *u = &units[i];
        writel((u->error_irq ? 1u : 0) | (u->event_irq ? 4u : 0), u->regs + IRQ_CTRL);
        if (u->dead || cr0(u, ON | CMDQ | EVENTQ) < 0)
            return -1;
    }
    return 0;
}

void iommu_hw_early(void) { }           /* (off, it lets everything through) */

void iommu_hw_off(void)
{
    for (int i = 0; i < nunits; i++)
        cr0(&units[i], 0);
}

/* a unit this can drive, its tables made; -1: not */
static int unit_new(int node)
{
    struct iommu_unit *u = &units[nunits];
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

const char iommu_hw_name[] = "SMMUv3";

int iommu_hw_find(void)
{
    for (int n = -1; nunits < IOMMU_UNITS && (n = fdt_find(n < 0 ? 0 : n, "arm,smmu-v3")) >= 0; )
        if (unit_new(n) < 0)
            return 0;
    return nunits;
}

struct iommu_unit *iommu_hw_unit(int node, int *sid_bits)
{
    for (int k = 0; k < nunits; k++)
        if (units[k].node == node) {
            *sid_bits = units[k].sid_bits;
            return &units[k];
        }
    return 0;
}

int iommu_hw_levels(void) { return 4; }
int iommu_hw_iova_bits(void) { return 48; }

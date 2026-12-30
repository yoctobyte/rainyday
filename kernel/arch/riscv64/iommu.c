/* Rainyday riscv64: the RISC-V IOMMU (its architecture specification 1.0), the
   arch's half of arch/common/iommu.h, where the device tree has one: a device
   of the platform's ("riscv,iommu") or a function on PCI's first bus
   ("riscv,pci-iommu"), whose registers are its BAR 0 and whose message
   registers are its MSI-X table. The device directory (three levels, by the device's number)
   says what becomes of each device's DMA: through as it is, refused (no valid
   entry), or by a domain's page tables, the CPU's own format (first stage).

   Every entry leads to one shared leaf, all "through", until a device of its
   is changed: then the tables on its way become its own.

   Message interrupts go to the IMSIC's page by the domain's tables, as the
   directory's own means for them (MSI page tables) are for guests. The IMSIC
   does not check who writes: a gated device can raise any of the kernel's,
   and the gate asks for a trusted owner (vfio.c). Without an IMSIC there are
   none, and a device has only its line. */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../mm.h"
#include "../../dev/pci.h"
#include "../common/iommu.h"
#include "riscv.h"

#define CAPS    0x000                   /* 9 Sv39, 10 Sv48, 22 the long directory entries, 29:28 how it interrupts */
#define FCTL    0x008                   /* 0 big-endian, 1 interrupts by lines */
#define DDTP    0x010                   /* 3:0 mode, 4 busy, the root's page from 10 on */
#define CQB     0x018
#define CQH     0x020
#define CQT     0x024
#define FQB     0x028
#define FQH     0x030
#define FQT     0x034
#define CQCSR   0x048                   /* 0 on, 1 interrupts, 11:8 errors, 16 it is on, 17 busy */
#define FQCSR   0x04C                   /* the same; 9:8 errors */
#define PQCSR   0x050
#define IPSR    0x054                   /* 0 commands, 1 faults */
#define ICVEC   0x2F8
#define MSI_CFG 0x300

#define MODE_OFF  0                     /* (as after a reset: nothing goes through) */
#define MODE_BARE 1                     /* everything does */
#define MODE_3LVL 4
#define BUSY      (1u << 4)
#define Q_ON      (1u << 16)
#define Q_BUSY    (1u << 17)

#define CQ_BITS 8                       /* a page each: 256 commands of 16 bytes, 128 faults of 32 */
#define FQ_BITS 7
#define IOTINVAL_VMA  1UL               /* (no operands: all of the first stage's) */
#define IOFENCE       2UL
#define IODIR_DDT     3UL

#define DEVICE_BITS 24
#define ENTRY(pa)   ((pa) >> 12 << 10 | 1)      /* the directory's: a table */
#define ENTRY_PA(e) (((e) >> 10 & 0xFFFFFFFFFFFUL) << 12)

static struct iommu_unit {
    volatile uint8_t *regs;
    int node, dead, irq, by_line;       /* irq: 0 none */
    int leaf_bits;                      /* devices in a leaf: 64 of 64 bytes, or 128 of 32 */
    uint64_t root, mid, pass;           /* the top; the shared tables */
    uint64_t cq, fq;
    uint32_t tail, head;
    int is_pci;                         /* a PCI function: which, and its BAR 0 */
    struct pci_dev fn;
    uint32_t bar[2];
} units[IOMMU_UNITS];
static int nunits, levels = 4;

const char iommu_hw_name[] = "RISC-V IOMMU";
int iommu_hw_levels(void) { return levels; }
int iommu_hw_iova_bits(void) { return 12 + 9 * levels - 1; }    /* (the upper half's addresses are sign extended) */

void iommu_hw_seen(const void *p, uint64_t n)   /* (it snoops) */
{
    (void)p; (void)n;
    __asm__ volatile ("fence rw, rw" : : : "memory");
}

static int wait32(struct iommu_unit *u, uint32_t r, uint32_t mask, uint32_t want)
{
    for (int i = 0; i < 10000000; i++) {
        if ((readl(u->regs + r) & mask) == want)
            return 0;
        __asm__ volatile ("nop");
    }
    return -1;
}

/* ---- commands ---- */

static void all_do(uint64_t what)       /* by every unit, and done when this returns */
{
    for (int i = 0; i < nunits; i++) {
        struct iommu_unit *u = &units[i];
        const uint64_t cmd[2] = { what, IOFENCE };
        if (u->dead)
            continue;
        for (int k = 0; k < 2; k++) {
            uint64_t *q = (uint64_t *)P2V(u->cq) + 2 * u->tail;
            q[0] = cmd[k];
            q[1] = 0;
            u->tail = (u->tail + 1) & ((1u << CQ_BITS) - 1);
        }
        iommu_hw_seen(0, 0);
        writel(u->tail, u->regs + CQT);
        if (wait32(u, CQH, ~0u, u->tail) < 0) {
            u->dead = 1;
            kprintf("rainyday: iommu: it does not take commands (%#x): no device is given out any more\n", readl(u->regs + CQCSR));
        }
    }
}

void iommu_hw_flush(void)
{
    iommu_hw_seen(0, 0);
    all_do(IOTINVAL_VMA);
}

/* ---- the directory ---- */

static uint64_t *leaf_of(struct iommu_unit *u, uint32_t sid)
{
    uint64_t *top = P2V(u->root), *mid = P2V(ENTRY_PA(top[sid >> (u->leaf_bits + 9)]));
    uint64_t *leaf = P2V(ENTRY_PA(mid[sid >> u->leaf_bits & 511]));
    return leaf + (sid & ((1u << u->leaf_bits) - 1)) * (512u >> u->leaf_bits);
}

/* *e's table is the shared one: a copy in its place */
static int own(uint64_t *e, uint64_t shared)
{
    if (ENTRY_PA(*e) != shared)
        return 0;
    uint64_t pa = frame_alloc();
    if (!pa)
        return -ENOMEM;
    memcpy(P2V(pa), P2V(shared), PAGE_SIZE);
    iommu_hw_seen(0, 0);
    *(volatile uint64_t *)e = ENTRY(pa);
    iommu_hw_seen(0, 0);
    return 0;
}

int iommu_hw_set(struct iommu_unit *u, uint32_t sid, int what, const struct iommu_domain *d)
{
    if (u->dead)
        return -EIO;
    uint64_t *top = (uint64_t *)P2V(u->root) + (sid >> (u->leaf_bits + 9));
    if (own(top, u->mid) < 0 || own((uint64_t *)P2V(ENTRY_PA(*top)) + (sid >> u->leaf_bits & 511), u->pass) < 0)
        return -ENOMEM;
    volatile uint64_t *c = leaf_of(u, sid);
    c[0] = 0;                           /* (nothing passes while it changes) */
    iommu_hw_seen(0, 0);
    all_do(IODIR_DDT);
    if (what != IOMMU_BLOCKED) {
        c[1] = 0;                       /* no second stage */
        c[2] = what == IOMMU_DOMAIN ? (uint64_t)d->id << 12 : 0;
        c[3] = what == IOMMU_DOMAIN ? d->hw : 0;
        iommu_hw_seen(0, 0);
        c[0] = 1;
        iommu_hw_seen(0, 0);
        all_do(IODIR_DDT);
    }
    all_do(IOTINVAL_VMA);
    return u->dead ? -EIO : 0;
}

int iommu_hw_is(struct iommu_unit *u, uint32_t sid, const struct iommu_domain *d)
{
    const uint64_t *c = leaf_of(u, sid);
    return !(c[0] & 1) ? IOMMU_BLOCKED : c[0] != 1 ? -1 : !c[3] ? IOMMU_PASS : !d || c[3] == d->hw ? IOMMU_DOMAIN : -1;
}

/* its tables as a directory entry names them: the mode (8 Sv39, 9 Sv48), the root's page */
int iommu_hw_domain(struct iommu_domain *d)
{
    d->hw = (uint64_t)(levels + 5) << 60 | d->root >> 12;
    return 0;
}

void iommu_hw_domain_gone(struct iommu_domain *d) { (void)d; }

/* ---- what it reports ---- */

static void fault_irq(void *arg)
{
    struct iommu_unit *u = arg;
    uint32_t tail, mask = (1u << FQ_BITS) - 1;
    uint64_t last[2] = { 0, 0 };
    int said = 0, same = 0;
    writel(readl(u->regs + IPSR), u->regs + IPSR);      /* (taken: another from here on interrupts again) */
    tail = readl(u->regs + FQT) & mask;
    __asm__ volatile ("fence r, r" : : : "memory");
    for (; u->head != tail; u->head = (u->head + 1) & mask) {
        const uint64_t *f = (const uint64_t *)P2V(u->fq) + 4 * u->head;
        uint32_t why = f[0] & 0xFFF, kind = (uint32_t)(f[0] >> 34) & 63, sid = (uint32_t)(f[0] >> 40);
        if (f[0] == last[0] && (f[2] & ~0xFFFULL) == last[1]) {
            same++;                     /* (a page's worth of small writes is as many faults) */
            continue;
        }
        last[0] = f[0];
        last[1] = f[2] & ~0xFFFULL;
        if (said++ < 8)
            kprintf("rainyday: iommu: blocked a DMA %s by device %#x (0000:%02x:%02x.%d) at %#llx (cause %u)\n",
                    (kind & 3) == 3 ? "write" : "read", sid, sid >> 8 & 0xFF, sid >> 3 & 31, sid & 7,
                    (unsigned long long)(f[2] & ~0xFFFULL), why);
    }
    if (said > 8)
        kprintf("rainyday: iommu: and %d more\n", said - 8 + same);
    writel(u->head, u->regs + FQH);
    uint32_t s = readl(u->regs + FQCSR);
    if (s & 0x300)                      /* (some lost, or the queue's memory: written back, cleared) */
        writel((s & 0x300) | 3, u->regs + FQCSR);
}

/* ---- on and off ---- */

static int directory(struct iommu_unit *u, uint64_t v)
{
    writeq(v, u->regs + DDTP);
    return wait32(u, DDTP, BUSY, 0) < 0 || (readq(u->regs + DDTP) & 15) != (v & 15) ? -1 : 0;
}

static int queue(struct iommu_unit *u, uint32_t r, uint32_t v)
{
    writel(v, u->regs + r);
    return wait32(u, r, Q_ON | Q_BUSY, v & 1 ? Q_ON : 0);
}

/* no translation, no queues, everything through (never "off" on the way if it
   can be helped: the kernel's devices may be at work); little-endian, and how
   it interrupts, which is set while it is off */
static int bare(struct iommu_unit *u)
{
    uint32_t how = u->by_line ? 2 : 0;
    if ((readl(u->regs + FCTL) & 3) != how) {
        if (directory(u, MODE_OFF) | queue(u, CQCSR, 0) | queue(u, FQCSR, 0) | queue(u, PQCSR, 0))
            return -1;
        writel(how, u->regs + FCTL);
    }
    return directory(u, MODE_BARE) | queue(u, CQCSR, 0) | queue(u, FQCSR, 0) | queue(u, PQCSR, 0) ||
           (readl(u->regs + FCTL) & 3) != how ? -1 : 0;
}

/* a PCI function's configuration as it must be for all the rest: after a
   suspend it comes before the other functions' (pci_resume_all) */
static void function_on(struct iommu_unit *u)
{
    if (!u->is_pci)
        return;
    pci_write32(&u->fn, 0x10, u->bar[0]);
    if ((u->bar[0] & 6) == 4)
        pci_write32(&u->fn, 0x14, u->bar[1]);
    pci_enable_mem_and_dma(&u->fn);
    int cap = u->irq ? pci_cap(&u->fn, 0x11) : 0;
    if (cap)                            /* MSI-X on, not masked as a whole */
        pci_write32(&u->fn, (uint8_t)cap, (pci_read32(&u->fn, (uint8_t)cap) & ~(1u << 30)) | 1u << 31);
}

static int start(struct iommu_unit *u)
{
    function_on(u);
    if (bare(u) < 0)
        return -1;
    writeq(0, u->regs + ICVEC);         /* (all by the first) */
    if (u->irq && !u->by_line) {
        uint64_t at;
        uint32_t data;
        if (msi_message(0, u->irq, &at, &data) == 0) {
            writeq(at, u->regs + MSI_CFG);
            writel(data, u->regs + MSI_CFG + 8);
            writel(0, u->regs + MSI_CFG + 12);
        }
    }
    writeq(u->cq >> 12 << 10 | (CQ_BITS - 1), u->regs + CQB);
    writeq(u->fq >> 12 << 10 | (FQ_BITS - 1), u->regs + FQB);
    writel(0, u->regs + CQT);
    writel(0, u->regs + FQH);
    if (queue(u, CQCSR, 1) < 0 || queue(u, FQCSR, u->irq ? 3 : 1) < 0)
        return -1;
    u->tail = readl(u->regs + CQH);
    u->head = readl(u->regs + FQT);
    u->dead = 0;
    return u->tail || u->head ? -1 : 0; /* (turned on, they begin at 0) */
}

int iommu_hw_on(void)
{
    static int told;
    for (int i = 0; !told && i < nunits; i++)
        if (units[i].irq && units[i].by_line)
            irq_register_arg(units[i].irq, fault_irq, &units[i]);
    told = 1;
    for (int i = 0; i < nunits; i++)
        if (start(&units[i]) < 0 || directory(&units[i], units[i].root >> 12 << 10 | MODE_3LVL) < 0)
            return -1;
    all_do(IODIR_DDT);
    all_do(IOTINVAL_VMA);
    for (int i = 0; i < nunits; i++)
        if (units[i].dead)
            return -1;
    return 0;
}

void iommu_hw_off(void)
{
    for (int i = 0; i < nunits; i++)
        bare(&units[i]);
}

static void quiet(void *arg) { (void)arg; }     /* (its suspend and resume: iommu_shutdown, iommu_resume) */

/* node's registers mapped, a PCI function's memory on; -1: none */
static int find_regs(struct iommu_unit *u, int node)
{
    uint64_t at = 0, size;
    int n;
    const uint8_t *reg = fdt_prop(node, "reg", &n);
    if (!fdt_is(node, "riscv,pci-iommu"))
        return fdt_reg(node, 0, &at, &size) < 0 || !(u->regs = ioremap(at, PAGE_SIZE)) ? -1 : 0;
    if (!reg || n < 4 || !pci_present())
        return -1;
    uint32_t rid = (uint32_t)fdt_cells(reg, 1) >> 8 & 0xFFFF;
    for (int i = 0; !at; i++) {
        if (pci_nth(i, &u->fn) < 0)
            return -1;
        if (((uint32_t)u->fn.bus << 8 | (uint32_t)u->fn.dev << 3 | u->fn.fn) == rid && !(at = pci_bar_addr(&u->fn, 0)))
            return -1;
    }
    u->is_pci = 1;
    u->bar[0] = pci_read32(&u->fn, 0x10);
    u->bar[1] = pci_read32(&u->fn, 0x14);
    pci_claim(&u->fn, "riscv-iommu");
    pci_set_pm(&u->fn, quiet, quiet, 0);
    function_on(u);
    return (u->regs = ioremap(at, PAGE_SIZE)) ? 0 : -1;
}

static int unit_new(int node)
{
    struct iommu_unit *u = &units[nunits];
    memset(u, 0, sizeof *u);
    if (find_regs(u, node) < 0)
        return -1;
    if (u->fn.bus) {                    /* (behind a bridge, which would have to be woken before it) */
        kprintf("rainyday: iommu: a RISC-V IOMMU on PCI bus %d: not used\n", u->fn.bus);
        return -1;
    }
    uint64_t caps = readq(u->regs + CAPS);
    if (!(caps >> 9 & 3)) {
        kprintf("rainyday: iommu: a RISC-V IOMMU without Sv39 or Sv48: not used\n");
        return -1;
    }
    if (!(caps >> 10 & 1))
        levels = 3;
    u->node = node;
    u->leaf_bits = caps >> 22 & 1 ? 6 : 7;
    u->root = frame_alloc();
    u->mid = frame_alloc();
    u->pass = frame_alloc();
    u->cq = frame_alloc();
    u->fq = frame_alloc();
    if (!u->root || !u->mid || !u->pass || !u->cq || !u->fq)
        return -1;
    uint64_t *root = P2V(u->root), *mid = P2V(u->mid), *pass = P2V(u->pass);
    for (int i = 0; i < 512; i++) {
        root[i] = i < 1 << (DEVICE_BITS - 9 - u->leaf_bits) ? ENTRY(u->mid) : 0;
        mid[i] = ENTRY(u->pass);
        pass[i] = i % (512 >> u->leaf_bits) == 0;       /* valid, and no translation */
    }
    int igs = (int)(caps >> 28 & 3), level = 1, irq = u->is_pci ? 0 : fdt_irq(node, 0, &level);
    if (igs != 0 && irq > 0) {
        u->by_line = 1;
        u->irq = irq;
        if (!level)
            irq_edge(irq);
    } else if (igs != 1) {
        irq = msi_alloc_arg(fault_irq, u);
        u->irq = irq > 0 ? irq : 0;
    }
    nunits++;
    return 0;
}

/* all through, by one this cannot drive too */
static int refused;
void iommu_hw_early(void)
{
    static const char *const kinds[] = { "riscv,iommu", "riscv,pci-iommu" };
    for (int k = 0, n = 0; k < 2; n < 0 ? (n = 0, k++) : 0) {
        struct iommu_unit other = { 0 }, *u = &other;
        if ((n = fdt_find(n, kinds[k])) < 0)
            continue;
        if (nunits < IOMMU_UNITS && unit_new(n) == 0)
            u = &units[nunits - 1];
        else if (find_regs(u, n) < 0)
            continue;
        else
            refused = 1;
        if (bare(u) < 0)
            kprintf("rainyday: iommu: the RISC-V IOMMU does not let devices through: their DMA may not work\n");
    }
}

int iommu_hw_find(void) { return refused ? 0 : nunits; }

struct iommu_unit *iommu_hw_unit(int node, int *sid_bits)
{
    for (int k = 0; k < nunits; k++)
        if (units[k].node == node) {
            *sid_bits = DEVICE_BITS;
            return &units[k];
        }
    return 0;
}

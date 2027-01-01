/* Rainyday, ARM's 64- and 32-bit machines: the interrupt controller: ARM's GIC, version 2 (its
   distributor and a CPU interface in memory) or 3 (a redistributor per CPU,
   the CPU interface in system registers), as the device tree says. One
   priority; shared interrupts go to the boot CPU. Version 3's are put in
   group 1 (non-secure); version 2's stay as they reset, as Linux leaves
   them: with the security extension the firmware put them in group 1 and
   our enable bits are group 1's, without it both are group 0's. Registers: ARM IHI 0048B and IHI 0069.
   Version 3's system registers: the arch's gic_arch.h (gicc_*).

   Numbers (INTIDs): 0..15 the CPUs' messages (SGI), 16..31 each CPU's own
   (PPI: its timer), 32 on shared (SPI). */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../proc.h"
#include "../../kprintf.h"
#include "../../panic.h"
#include "../../random.h"
#include "../../lib/fdt.h"
#include "gic_arch.h"

/* the distributor */
#define GICD_CTLR       0x0000
#define GICD_TYPER      0x0004
#define GICD_IGROUPR    0x0080
#define GICD_ISENABLER  0x0100
#define GICD_ICENABLER  0x0180
#define GICD_ICPENDR    0x0280
#define GICD_ICACTIVER  0x0380
#define GICD_IPRIORITYR 0x0400
#define GICD_ITARGETSR  0x0800
#define GICD_ICFGR      0x0C00
#define GICD_SGIR       0x0F00
#define GICD_IROUTER    0x6000
/* version 2's CPU interface */
#define GICC_CTLR       0x00
#define GICC_PMR        0x04
#define GICC_IAR        0x0C
#define GICC_EOIR       0x10
/* version 3's redistributor: a frame for itself, one for SGIs and PPIs */
#define GICR_TYPER      0x0008
#define GICR_WAKER      0x0014
#define GICR_SGI        0x10000
#define GICR_FRAMES     0x20000

#define PRIORITY        0xA0
#define SPURIOUS        1020            /* 1020..1023: nothing pending */

static int version;                     /* 0: none yet */
static volatile uint8_t *dist, *cpuif, *redist[MAXCPU];
static uint64_t redist_size, redist_pa;
static volatile uint8_t *redists;
static int nirq;                        /* INTIDs the distributor has */
static uint8_t v2_mask[MAXCPU];         /* version 2: each CPU's bit in ITARGETSR and SGIR */

#define NIRQ 1020
#define NLINE 64                        /* handlers on shared lines, all together */
static struct line {
    int irq;
    void (*fn)(void);
    void (*fn_arg)(void *);
    void *arg;
} lines[NLINE];
static void (*percpu[32])(int user);
static uint32_t counts[MAXCPU][NIRQ + NLPI];    /* (the LPIs last) */

static int is_lpi(int irq) { return irq >= LPI_FIRST && irq < LPI_FIRST + NLPI; }

static uint32_t d32(uint32_t r) { return readl(dist + r); }
static void dw32(uint32_t r, uint32_t v) { writel(v, dist + r); }

static void dist_wait(void)             /* version 3: until a change of enables has taken effect */
{
    if (version == 3)
        for (int i = 0; i < 1000000 && (d32(GICD_CTLR) >> 31); i++)
            __asm__ volatile ("yield");
}

/* ---- the device tree ---- */

/* an interrupt specifier: { 0 SPI or 1 PPI, number, flags (1 and 2 edge, 4 and 8 level) } */
int irq_spec(const uint32_t *c, int n, int *level)
{
    if (n < 3 || c[0] > 1)
        return -1;
    *level = (c[2] & 0xC) != 0;
    return (int)(c[1] + (c[0] ? 16 : 32));
}

static volatile uint8_t *map_reg(int node, int i, uint64_t *size)
{
    uint64_t a, n;
    if (fdt_reg(node, i, &a, &n) < 0)
        return 0;
    if (size)
        *size = n;
    return ioremap(a, n);
}

/* ---- setting up ---- */

static void private_init(volatile uint8_t *r)   /* SGIs and PPIs: off, idle */
{
    writel(0xFFFFFFFF, r + GICD_ICENABLER);
    writel(0xFFFFFFFF, r + GICD_ICPENDR);
    writel(0xFFFFFFFF, r + GICD_ICACTIVER);
    if (version == 3)
        writel(0xFFFFFFFF, r + GICD_IGROUPR);
    for (int i = 0; i < 32; i += 4)
        writel(PRIORITY * 0x01010101u, r + GICD_IPRIORITYR + i);
    writel(0x0000FFFF, r + GICD_ISENABLER);     /* the messages: on */
}

static void v3_cpu(int cpu)
{
    uint64_t me = gic_mpidr();
    uint32_t aff = (uint32_t)((me >> 32 & 0xFF) << 24 | (me & 0xFFFFFF));
    for (uint64_t at = 0; at + GICR_FRAMES <= redist_size;) {
        volatile uint8_t *r = redists + at;
        uint64_t type = readq(r + GICR_TYPER);
        if ((uint32_t)(type >> 32) == aff) {
            redist[cpu] = r;
            break;
        }
        if (type & 0x10)                /* the last */
            break;
        at += type & 2 ? 2 * GICR_FRAMES : GICR_FRAMES;        /* (VLPIS: two frames more) */
    }
    if (!redist[cpu])
        panic("GIC: no redistributor for this CPU");
    volatile uint8_t *r = redist[cpu];
    writel(readl(r + GICR_WAKER) & ~2u, r + GICR_WAKER);        /* awake */
    for (int i = 0; i < 1000000 && (readl(r + GICR_WAKER) & 4); i++)
        __asm__ volatile ("yield");
    private_init(r + GICR_SGI);
    gicc_on();
}

void gic_cpu_init(void)
{
    int cpu = cpu_index();
    if (version == 3) {
        v3_cpu(cpu);
    } else if (version == 2) {
        v2_mask[cpu] = (uint8_t)d32(GICD_ITARGETSR);   /* (its own bit, in its private ones) */
        if (!v2_mask[cpu])
            v2_mask[cpu] = (uint8_t)(1 << cpu);
        private_init(dist);
        writel(0xF0, cpuif + GICC_PMR);
        writel(1, cpuif + GICC_CTLR);
    }
}

static uint64_t v2m_pa;
static int msi_first, msi_count;        /* the interrupts messages can raise: a v2m frame's, or LPIs */
static void v2m_init(void);

/* the distributor, every shared interrupt off, and the boot CPU's part */
static void dist_init(void)
{
    dw32(GICD_CTLR, 0);
    dist_wait();
    for (int i = 32; i < nirq; i += 32) {
        dw32(GICD_ICENABLER + (uint32_t)i / 8, 0xFFFFFFFF);
        dw32(GICD_ICPENDR + (uint32_t)i / 8, 0xFFFFFFFF);
        dw32(GICD_ICACTIVER + (uint32_t)i / 8, 0xFFFFFFFF);
        if (version == 3)
            dw32(GICD_IGROUPR + (uint32_t)i / 8, 0xFFFFFFFF);
    }
    for (int i = 32; i < nirq; i += 4)
        dw32(GICD_IPRIORITYR + (uint32_t)i, PRIORITY * 0x01010101u);
    dist_wait();
    dw32(GICD_CTLR, version == 3 ? 0x12 : 1);   /* (version 3: affinity routing, group 1) */
    dist_wait();
    gic_cpu_init();
    for (int i = 32; i < nirq; i++)
        if (version == 3)
            writeq(gic_mpidr() & 0xFF00FFFFFFULL, dist + GICD_IROUTER + 8 * i);
        else
            writeb(v2_mask[cpu_index()], dist + GICD_ITARGETSR + i);
}

int gic_init(void)
{
    static const char *const v2[] = { "arm,cortex-a15-gic", "arm,gic-400", "arm,cortex-a7-gic", "arm,cortex-a9-gic" };
    int node = fdt_find(0, "arm,gic-v3");
    if (node >= 0) {
        version = 3;
        redists = map_reg(node, 1, &redist_size);
    } else {
        for (unsigned i = 0; i < sizeof v2 / sizeof v2[0] && node < 0; i++)
            node = fdt_find(0, v2[i]);
        if (node < 0)
            return -1;
        version = 2;
        cpuif = map_reg(node, 1, 0);
    }
    dist = map_reg(node, 0, 0);
    if (!dist || (version == 3 ? !redists : !cpuif)) {
        version = 0;
        return -1;
    }
    nirq = (int)((d32(GICD_TYPER) & 31) + 1) * 32;
    if (nirq > NIRQ)
        nirq = NIRQ;
    dist_init();
    uint64_t size;
    if (version == 3 && redist[cpu_index()] && fdt_reg(node, 1, &redist_pa, &size) == 0 &&
        its_init(redist[cpu_index()], redist_pa + (uint64_t)(redist[cpu_index()] - redists)) == 0) {
        msi_first = LPI_FIRST;
        msi_count = NLPI;
    } else {
        v2m_init();
    }
    kprintf("rainyday: GICv%d, %d interrupts, %d for messages%s\n", version, nirq, msi_count,
            is_lpi(msi_first) ? " (ITS)" : "");
    return 0;
}

/* ---- the machine off and on again (hibernation) ---- */

static uint32_t kept_on[NIRQ / 32 + 1], kept_edge[NIRQ / 16 + 1];

/* what is on, kept; then nothing comes any more, nor does the controller
   write to memory. -1: it cannot be stopped */
int gic_suspend(void)
{
    for (int i = 32; i < nirq; i += 32)
        kept_on[i / 32] = d32(GICD_ISENABLER + (uint32_t)i / 8);
    for (int i = 32; i < nirq; i += 16)
        kept_edge[i / 16] = d32(GICD_ICFGR + (uint32_t)i / 4);
    dw32(GICD_CTLR, 0);
    dist_wait();
    return is_lpi(msi_first) ? its_stop() : 0;
}

/* asleep: these lines only, as CPUs' messages have nobody to send them */
void gic_wake(const int *irq, int n)
{
    if (!n)
        return;
    dist_init();
    for (int i = 0; i < n; i++) {
        if (irq[i] < 32 || irq[i] >= nirq)
            continue;
        dw32(GICD_ICFGR + (uint32_t)irq[i] / 16 * 4, kept_edge[irq[i] / 16]);
        dw32(GICD_ISENABLER + (uint32_t)irq[i] / 32 * 4, 1u << (irq[i] % 32));
    }
    dist_wait();
}

void gic_resume(void)
{
    dist_init();
    for (int i = 32; i < nirq; i += 16)
        dw32(GICD_ICFGR + (uint32_t)i / 4, kept_edge[i / 16]);
    if (is_lpi(msi_first))
        its_resume();
    for (int i = 32; i < nirq; i += 32)
        dw32(GICD_ISENABLER + (uint32_t)i / 8, kept_on[i / 32]);
}

/* ---- lines ---- */

void irq_unmask(int irq)
{
    if (irq < 32 || irq >= nirq)
        return;
    dw32(GICD_ISENABLER + (uint32_t)irq / 32 * 4, 1u << (irq % 32));
}

void irq_mask(int irq)
{
    if (is_lpi(irq)) {
        its_unmap(irq);
        return;
    }
    dw32(GICD_ICENABLER + (uint32_t)irq / 32 * 4, 1u << (irq % 32));
    dist_wait();
}

/* edge or level: set while the line is off */
static void trigger(int irq, int edge)
{
    uint32_t r = GICD_ICFGR + (uint32_t)irq / 16 * 4, bit = 2u << (irq % 16 * 2);
    dw32(r, edge ? d32(r) | bit : d32(r) & ~bit);
}

void irq_edge(int irq)
{
    if (irq >= 32 && irq < nirq)
        trigger(irq, 1);
}

static int add(int irq, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    if ((irq < 32 || irq >= nirq) && !is_lpi(irq))
        return -1;
    for (int i = 0; i < NLINE; i++)
        if (!lines[i].irq) {
            lines[i] = (struct line){ irq, fn, fn_arg, arg };
            irq_unmask(irq);
            return 0;
        }
    return -1;
}

static void drop(int irq, void (*fn_arg)(void *), void *arg)
{
    int left = 0;
    for (int i = 0; i < NLINE; i++) {
        if (lines[i].irq == irq && lines[i].fn_arg == fn_arg && lines[i].arg == arg)
            lines[i] = (struct line){ 0, 0, 0, 0 };
        left += lines[i].irq == irq;
    }
    if (!left && irq >= 32 && irq < nirq)
        irq_mask(irq);
}

void irq_register(int irq, void (*fn)(void))
{
    for (int i = 0; i < NLINE; i++)
        if (irq && lines[i].irq == irq && lines[i].fn == fn)
            return;
    if (add(irq, fn, 0, 0) < 0)
        kprintf("rainyday: interrupt %d: no handler possible\n", irq);
}

int irq_register_arg(int irq, void (*fn)(void *), void *arg) { return add(irq, 0, fn, arg); }
void irq_unregister_arg(int irq, void (*fn)(void *), void *arg) { drop(irq, fn, arg); }

int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci)
{
    if (gsi < 32 || (int)gsi >= nirq)
        return -1;
    trigger((int)gsi, !pci);
    return add((int)gsi, fn, 0, 0);
}

int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    return add((int)gsi, fn_arg ? 0 : fn, fn_arg, arg);
}

void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg) { drop((int)gsi, fn_arg, arg); }

/* message-signalled ones: a GICv2m frame (ARM's Server Base System
   Architecture): a device writes a shared interrupt's number there, and it
   comes, an edge. Or version 3's ITS (its.c). */
#define V2M_TYPER   0x008               /* the first number, bits 25:16; how many, 9:0 */
#define V2M_SETSPI  0x040

static void v2m_init(void)
{
    uint64_t n;
    int f = fdt_find(0, "arm,gic-v2m-frame");
    volatile uint8_t *r = f >= 0 && fdt_reg(f, 0, &v2m_pa, &n) == 0 ? ioremap(v2m_pa, n) : 0;
    if (!r)
        return;
    uint32_t t = readl(r + V2M_TYPER);
    msi_first = (int)(t >> 16 & 0x3FF);
    msi_count = (int)(t & 0x3FF);
    if (msi_first < 32 || msi_first + msi_count > nirq)
        msi_count = 0;
}

int msi_message(uint32_t dev, int irq, uint64_t *address, uint32_t *data)
{
    if (is_lpi(irq))
        return its_map(dev, irq, address, data);
    *address = v2m_pa + V2M_SETSPI;
    *data = (uint32_t)irq;
    return 0;
}

/* where the messages are written; and whether each is checked for who sent it */
uint64_t msi_doorbell(void) { return is_lpi(msi_first) ? its_doorbell() : msi_count ? v2m_pa + V2M_SETSPI : 0; }
int msi_checked(void) { return is_lpi(msi_first); }

static int msi(void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    for (int irq = msi_first; irq < msi_first + msi_count; irq++) {
        int used = 0;
        for (int i = 0; i < NLINE; i++)
            used |= lines[i].irq == irq;
        if (used)
            continue;
        if (!is_lpi(irq)) {
            trigger(irq, 1);
            dw32(GICD_ICPENDR + (uint32_t)irq / 32 * 4, 1u << (irq % 32));
        }
        return add(irq, fn, fn_arg, arg) == 0 ? irq : -1;
    }
    return -1;
}

int msi_alloc(void (*fn)(void)) { return msi(fn, 0, 0); }
int msi_alloc_arg(void (*fn)(void *), void *arg) { return msi(0, fn, arg); }

void msi_free(int vec)
{
    if (vec < msi_first || vec >= msi_first + msi_count)
        return;
    irq_mask(vec);
    for (int i = 0; i < NLINE; i++)
        if (lines[i].irq == vec)
            lines[i] = (struct line){ 0, 0, 0, 0 };
}

void irq_percpu(int irq, void (*fn)(int user))
{
    if (irq >= 16 && irq < 32)
        percpu[irq] = fn;
}

void irq_percpu_on(int irq)
{
    volatile uint8_t *r = version == 3 ? redist[cpu_index()] + GICR_SGI : dist;
    if (version && irq >= 16 && irq < 32)
        writel(1u << irq, r + GICD_ISENABLER);
}

void irq_percpu_active(int irq, int on)
{
    volatile uint8_t *r = version == 3 ? redist[cpu_index()] + GICR_SGI : dist;
    if (version) {
        writel(1u << irq, r + (on ? 0x300 : 0x380));    /* ISACTIVER0, ICACTIVER0 */
        dsb_sy();
    }
}

/* ---- the CPUs' messages ---- */

void ipi_send(int cpu, int sgi)
{
    dsb_ishst();                        /* (what it is about is seen first) */
    if (version == 3) {
        uint64_t a = cpus[cpu].mpidr;
        gicc_sgi((a >> 32 & 0xFF) << 48 | (a >> 16 & 0xFF) << 32 | (a >> 8 & 0xFF) << 16 |
                     (a >> 4 & 0xF) << 44 | (uint64_t)sgi << 24 | 1ULL << (a & 0xF));
    } else if (version == 2) {
        dw32(GICD_SGIR, (uint32_t)v2_mask[cpu] << 16 | (uint32_t)sgi);
    }
}

/* ---- taking them ---- */

void gic_handle(int user)
{
    for (;;) {
        uint32_t iar = version == 3 ? gicc_ack() : readl(cpuif + GICC_IAR);
        dsb_sy();
        uint32_t irq = version == 3 ? iar & 0xFFFFFF : iar & 0x3FF;
        if (irq >= SPURIOUS && !is_lpi((int)irq))
            return;
        counts[cpu_index()][is_lpi((int)irq) ? NIRQ + irq - LPI_FIRST : irq]++;
        if (irq < 16) {
            smp_ipi((int)irq);
        } else {
            random_add_interrupt((int)irq);
            if (irq < 32) {
                if (percpu[irq])
                    percpu[irq](user);
            } else {
                int any = 0;
                for (int i = 0; i < NLINE; i++) {
                    struct line l = lines[i];
                    if (l.irq != (int)irq)
                        continue;
                    any = 1;
                    if (l.fn)
                        l.fn();
                    else if (l.fn_arg)
                        l.fn_arg(l.arg);
                }
                if (!any)
                    irq_mask((int)irq);     /* (nobody's: it would come again for ever) */
            }
        }
        dsb_sy();
        if (version == 3) {
            gicc_eoi(iar);
        } else {
            writel(iar, cpuif + GICC_EOIR);
        }
    }
}

/* ---- /proc/interrupts, /proc/stat's intr ---- */

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int c = 0; c < MAXCPU; c++)
        for (int i = 0; i < NIRQ + NLPI; i++)
            t += counts[c][i];
    return t;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_interrupts(char *buf, size_t n)
{
    static const char *const ipi[] = { "reschedule", "leave a page table", "stop" };
    long len = 0;
    APPEND("    ");
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            APPEND("       CPU%-2d", c);
    APPEND("\n");
    for (int i = 0; i < NIRQ + NLPI; i++) {
        uint64_t t = 0;
        for (int c = 0; c < MAXCPU; c++)
            t += counts[c][i];
        if (!t)
            continue;
        APPEND("%3d:", i < NIRQ ? i : i - NIRQ + LPI_FIRST);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", counts[c][i]);
        APPEND("  GICv%d  %s\n", version, i < 3 ? ipi[i] : i < 32 ? "arch_timer" : "device");
    }
    return len;
}

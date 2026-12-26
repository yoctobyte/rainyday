/* Rainyday loongarch64: the interrupt controllers. The extended one of the CPU
   package (EIOINTC) has 256 vectors; a device's message is a write of a
   vector's number to one address (PCH-MSI), and the bridge's lines (PCH-PIC)
   are given a vector each, their own number. All vectors go to the boot CPU,
   there all to one line of the CPU's (IRQ_EXTERNAL). */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../random.h"
#include "../../lib/fdt.h"
#include "loongarch.h"

/* EIOINTC, by IOCSR */
#define MISC_FUNC  0x420                /* bit 48: it is on */
#define NODEMAP    0x14a0
#define IPMAP      0x14c0               /* a byte for 32 vectors: which of the CPU's lines, a bit each from line 2 on */
#define ENABLE     0x1600
#define BOUNCE     0x1680
#define ISR        0x1800
#define ROUTE      0x1c00               /* a byte a vector: which cores, a bit each */

/* PCH-PIC, in memory */
#define PIC_MASK   0x020
#define PIC_HTMSI  0x040                /* a line is sent on as its vector */
#define PIC_EDGE   0x060
#define PIC_CLEAR  0x080
#define PIC_ROUTE  0x100
#define PIC_VECTOR 0x200
#define PIC_POL    0x3e0

#define NVEC  256
#define NLINES 32                       /* the bridge's lines */
#define NHAND 96                        /* handlers, all together */
static struct hand {
    int vec;
    void (*fn)(void);
    void (*fn_arg)(void *);
    void *arg;
} hands[NHAND];

static volatile uint8_t *pic;
static uint64_t msi_at;                 /* the messages' address; 0: none */
static int msi_first, msi_end;
static uint32_t edges, held;            /* lines that pulse; masked by their drivers */
static uint8_t msi_used[NVEC];
static uint32_t counts[NVEC];           /* (all on the boot CPU) */
static uint32_t own[MAXCPU][2];         /* each CPU's timer, messages */

void irq_count(int line) { own[cpu_index()][line == IRQ_IPI]++; }

int irq_spec(const uint32_t *c, int n, int *level)      /* { a line, its type } */
{
    if (n < 1 || c[0] == 0 || c[0] >= NLINES)
        return -1;
    *level = n < 2 || (c[1] & 12) != 0;
    return (int)c[0];
}

static void vector_enable(int v, int on)
{
    uint32_t r = ENABLE + (uint32_t)v / 32 * 4, bit = 1u << (v % 32), was = iocsr_read(r);
    iocsr_write(r, on ? was | bit : was & ~bit);
}

static void line_mask(int irq, int masked)
{
    uint32_t was = readl(pic + PIC_MASK), bit = 1u << irq;
    writel(masked ? was | bit : was & ~bit, pic + PIC_MASK);
}

static void set_up(void)                /* nothing on yet */
{
    iocsr_write64(MISC_FUNC, iocsr_read64(MISC_FUNC) | 1UL << 48);
    for (uint32_t i = 0; i < 8; i += 2)
        iocsr_write(NODEMAP + i * 2, (1u << (i + 1)) << 16 | 1u << i);
    for (uint32_t i = 0; i < 8; i += 4)
        iocsr_write(IPMAP + i, 0x01010101u << (IRQ_EXTERNAL - 2));
    for (uint32_t i = 0; i < NVEC; i += 4)
        iocsr_write(ROUTE + i, 0x01010101u << (cpus[0].id & 3));
    for (uint32_t i = 0; i < NVEC / 8; i += 4) {
        iocsr_write(ENABLE + i, 0);
        iocsr_write(BOUNCE + i, 0);
        iocsr_write(ISR + i, 0xFFFFFFFFu);
    }

    writel(0xFFFFFFFFu, pic + PIC_MASK);
    writel(0xFFFFFFFFu, pic + PIC_HTMSI);
    writel(0, pic + PIC_EDGE);          /* (levels, active high: PCI's as the bridge has them) */
    writel(0, pic + PIC_POL);
    for (int i = 0; i < NLINES; i++) {
        writeb(1, pic + PIC_ROUTE + i);
        writeb((uint8_t)i, pic + PIC_VECTOR + i);
    }
    writel(0xFFFFFFFFu, pic + PIC_CLEAR);
}

/* hibernation: which vectors and lines are on; the rest is known here */
static uint32_t kept[NVEC / 32], kept_mask;

void eiointc_suspend(void)
{
    kept_mask = readl(pic + PIC_MASK);
    writel(0xFFFFFFFFu, pic + PIC_MASK);
    for (uint32_t i = 0; i < NVEC / 32; i++) {
        kept[i] = iocsr_read(ENABLE + i * 4);
        iocsr_write(ENABLE + i * 4, 0);
    }
}

void eiointc_resume(void)
{
    set_up();
    writel(edges, pic + PIC_EDGE);
    for (uint32_t i = 0; i < NVEC / 32; i++)
        iocsr_write(ENABLE + i * 4, kept[i]);
    writel(kept_mask, pic + PIC_MASK);
}

int eiointc_init(void)
{
    uint64_t a, n;
    int node = fdt_find(0, "loongson,pch-pic-1.0");
    if ((fdt_find(0, "loongson,ls2k2000-eiointc") < 0 && fdt_find(0, "loongson,ls2k0500-eiointc") < 0) ||
        node < 0 || fdt_u32(node, "loongson,pic-base-vec", 0) != 0 || fdt_reg(node, 0, &a, &n) < 0 ||
        !(pic = ioremap(a, n)))
        return -1;

    set_up();
    node = fdt_find(0, "loongson,pch-msi-1.0");
    if (node >= 0 && fdt_reg(node, 0, &a, &n) == 0) {
        msi_at = a;
        msi_first = (int)fdt_u32(node, "loongson,msi-base-vec", 0);
        msi_end = msi_first + (int)fdt_u32(node, "loongson,msi-num-vecs", 0);
        if (msi_first < NLINES)
            msi_first = NLINES;
        if (msi_end > NVEC)
            msi_end = NVEC;
    }
    kprintf("rainyday: EIOINTC, %d vectors: %d lines, %d messages\n", NVEC, NLINES, msi_end > msi_first ? msi_end - msi_first : 0);
    return 0;
}

void irq_unmask(int irq)
{
    if (irq < 1 || irq >= NLINES)
        return;
    held &= ~(1u << irq);
    vector_enable(irq, 1);
    line_mask(irq, 0);
}

void irq_mask(int irq)
{
    if (irq < 1 || irq >= NLINES)
        return;
    held |= 1u << irq;
    line_mask(irq, 1);
}

void irq_edge(int irq)
{
    if (irq < 1 || irq >= NLINES)
        return;
    edges |= 1u << irq;
    writel(edges, pic + PIC_EDGE);
}

static int add(int vec, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    for (int i = 0; i < NHAND; i++)
        if (!hands[i].vec) {
            hands[i] = (struct hand){ vec, fn, fn_arg, arg };
            return 0;
        }
    return -1;
}

static int add_line(int irq, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    if (irq < 1 || irq >= NLINES || add(irq, fn, fn_arg, arg) < 0)
        return -1;
    irq_unmask(irq);
    return 0;
}

static void drop(int irq, void (*fn_arg)(void *), void *arg)
{
    int left = 0;
    for (int i = 0; i < NHAND; i++) {
        if (hands[i].vec == irq && hands[i].fn_arg == fn_arg && hands[i].arg == arg)
            hands[i] = (struct hand){ 0, 0, 0, 0 };
        left += hands[i].vec == irq;
    }
    if (!left && irq >= 1 && irq < NLINES)
        line_mask(irq, 1);
}

void irq_register(int irq, void (*fn)(void))
{
    for (int i = 0; i < NHAND; i++)
        if (irq && hands[i].vec == irq && hands[i].fn == fn)
            return;
    if (add_line(irq, fn, 0, 0) < 0)
        kprintf("rainyday: interrupt %d: no handler possible\n", irq);
}

int irq_register_arg(int irq, void (*fn)(void *), void *arg) { return add_line(irq, 0, fn, arg); }
void irq_unregister_arg(int irq, void (*fn)(void *), void *arg) { drop(irq, fn, arg); }
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci) { (void)pci; return add_line((int)gsi, fn, 0, 0); }

int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    return add_line((int)gsi, fn_arg ? 0 : fn, fn_arg, arg);
}

void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg) { drop((int)gsi, fn_arg, arg); }

/* ---- messages ---- */

static int msi_new(void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    for (int v = msi_first; msi_at && v < msi_end; v++) {
        if (msi_used[v])
            continue;
        if (add(v, fn, fn_arg, arg) < 0)
            return -1;
        msi_used[v] = 1;
        vector_enable(v, 1);
        return v;
    }
    return -1;
}

int msi_alloc(void (*fn)(void)) { return msi_new(fn, 0, 0); }
int msi_alloc_arg(void (*fn)(void *), void *arg) { return msi_new(0, fn, arg); }

void msi_free(int vec)
{
    if (vec < msi_first || vec >= msi_end || !msi_used[vec])
        return;
    vector_enable(vec, 0);
    for (int i = 0; i < NHAND; i++)
        if (hands[i].vec == vec)
            hands[i] = (struct hand){ 0, 0, 0, 0 };
    iocsr_write(ISR + (uint32_t)vec / 32 * 4, 1u << (vec % 32));        /* (one that came late) */
    msi_used[vec] = 0;
}

int msi_message(uint32_t dev, int irq, uint64_t *address, uint32_t *data)
{
    (void)dev;
    if (!msi_at || irq < msi_first || irq >= msi_end)
        return -ENOSYS;
    *address = msi_at;
    *data = (uint32_t)irq;
    return 0;
}

static void one(int v)
{
    int any = 0;
    counts[v]++;
    random_add_interrupt(v);
    int level = v < NLINES && !(edges >> v & 1);
    if (level)                          /* seen again, if it still is one, when unmasked */
        line_mask(v, 1);
    else if (v < NLINES)                /* (before the handler: the next one counts) */
        writel(1u << v, pic + PIC_CLEAR);
    for (int i = 0; i < NHAND; i++) {
        struct hand h = hands[i];
        if (h.vec != v || !v)
            continue;
        any = 1;
        if (h.fn)
            h.fn();
        else if (h.fn_arg)
            h.fn_arg(h.arg);
    }
    if (level) {
        writel(1u << v, pic + PIC_CLEAR);
        if (any && !(held >> v & 1))                        /* (nobody's: left masked, or it would come for ever) */
            line_mask(v, 0);
    }
}

void eiointc_handle(void)
{
    if (cpu_index() != 0 || !pic)
        return;
    for (uint32_t w = 0; w < NVEC / 32; w++) {
        uint32_t got = iocsr_read(ISR + w * 4);
        if (!got)
            continue;
        iocsr_write(ISR + w * 4, got);  /* (taken: one that comes from here on is a new one) */
        while (got) {
            int b = __builtin_ctz(got);
            got &= got - 1;
            one((int)w * 32 + b);
        }
    }
}

/* ---- /proc/interrupts, /proc/stat's intr ---- */

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int i = 0; i < NVEC; i++)
        t += counts[i];
    for (int c = 0; c < MAXCPU; c++)
        t += (uint64_t)own[c][0] + own[c][1];
    return t;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

long arch_interrupts(char *buf, size_t n)
{
    long len = 0;
    APPEND("    ");
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            APPEND("       CPU%-2d", c);
    APPEND("\n");
    for (int i = 1; i < NVEC; i++) {
        if (!counts[i])
            continue;
        APPEND("%3d:", i);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", c ? 0 : counts[i]);
        APPEND("  %s  device\n", i < NLINES ? "PCH-PIC" : "PCH-MSI");
    }
    static const char *const names[2][2] = { { "TMR", "timer" }, { "IPI", "messages between CPUs" } };
    for (int k = 0; k < 2; k++) {
        APPEND("%s:", names[k][0]);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", own[c][k]);
        APPEND("  %s\n", names[k][1]);
    }
    return len;
}

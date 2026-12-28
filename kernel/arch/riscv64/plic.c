/* Rainyday riscv64: the platform interrupt controller (RISC-V's PLIC, its
   specification 1.0.0): up to 1023 lines, each with a priority; a context
   per CPU and mode with its own enables, threshold and claim register. All
   lines go to the boot CPU. Where aia.c has found the newer controllers, it is
   asked in the PLIC's place, and has interrupts by message too (from AIA_MSI
   on); the handlers are here for both. */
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
#include "riscv.h"

#define PRIORITY(irq)   (4 * (uint32_t)(irq))
#define ENABLE(ctx)     (0x2000 + 0x80 * (uint32_t)(ctx))
#define THRESHOLD(ctx)  (0x200000 + 0x1000 * (uint32_t)(ctx))
#define CLAIM(ctx)      (0x200004 + 0x1000 * (uint32_t)(ctx))

#define NIRQ  (AIA_MSI + AIA_MSI_MAX)
#define NLINE 64                        /* handlers on shared lines, all together */
static struct line {
    int irq;
    void (*fn)(void);
    void (*fn_arg)(void *);
    void *arg;
} lines[NLINE];

static volatile uint8_t *plic;
static int aia;                         /* aia.c's, not a PLIC */
static int nirq, ctx = -1;              /* lines it has; the boot CPU's supervisor context */
static uint32_t counts[NIRQ];           /* (all on the boot CPU) */
static uint32_t own[MAXCPU][16];        /* each CPU's timer and messages, by scause */

void irq_count(int cause) { own[cpu_index()][cause & 15]++; }

int irq_spec(const uint32_t *c, int n, int *level)      /* { its number }: the PLIC takes them all as levels */
{
    if (aia)
        return aia_spec(c, n, level);
    if (n < 1 || c[0] == 0 || (int)c[0] >= nirq)
        return -1;
    *level = 1;
    return (int)c[0];
}

/* the context whose interrupts-extended entry is the boot CPU's own
   controller with the supervisor's external interrupt */
int riscv_context(int node)
{
    int n;
    const uint8_t *x = fdt_prop(node, "interrupts-extended", &n);
    for (int i = 0; x && (i + 1) * 8 <= n; i++) {
        int intc = fdt_phandle((uint32_t)fdt_cells(x + i * 8, 1)), l;
        if (intc < 0 || fdt_cells(x + i * 8 + 4, 1) != IRQ_EXTERNAL)
            continue;
        const void *reg = fdt_prop(fdt_parent(intc), "reg", &l);
        if (reg && fdt_cells(reg, l >= 8 ? 2 : 1) == cpus[0].hart)
            return i;
    }
    return -1;
}

int plic_init(void)
{
    if (aia_init(&nirq) == 0) {
        aia = 1;
        return 0;
    }
    int node = fdt_find(0, "riscv,plic0");
    if (node < 0)
        node = fdt_find(0, "sifive,plic-1.0.0");
    uint64_t a, n;
    if (node < 0 || fdt_reg(node, 0, &a, &n) < 0 || (ctx = riscv_context(node)) < 0 || !(plic = ioremap(a, n)))
        return -1;
    nirq = (int)fdt_u32(node, "riscv,ndev", 0) + 1;
    if (nirq > AIA_MSI)
        nirq = AIA_MSI;
    for (int i = 1; i < nirq; i++)
        writel(1, plic + PRIORITY(i));
    for (int i = 0; i < nirq; i += 32)
        writel(0, plic + ENABLE(ctx) + i / 8);
    writel(0, plic + THRESHOLD(ctx));
    kprintf("rainyday: PLIC, %d interrupts\n", nirq - 1);
    return 0;
}

void irq_unmask(int irq)
{
    if (irq < 1 || irq >= nirq)
        return;
    if (aia) {
        aia_unmask(irq);
        return;
    }
    volatile uint8_t *r = plic + ENABLE(ctx) + irq / 32 * 4;
    writel(readl(r) | 1u << (irq % 32), r);
    writel((uint32_t)irq, plic + CLAIM(ctx));   /* (masked by its handler: that one was not completed) */
}

/* hibernation: which lines are on is all of its state that matters */
static uint32_t kept[AIA_MSI / 32];

void plic_suspend(void)
{
    if (aia) {
        aia_suspend();
        return;
    }
    for (int i = 0; i < nirq; i += 32) {
        kept[i / 32] = readl(plic + ENABLE(ctx) + i / 8);
        writel(0, plic + ENABLE(ctx) + i / 8);
    }
}

/* asleep: these lines only, to wake the machine */
void plic_wake(const int *irq, int n)
{
    if (aia && n)
        aia_wake(irq, n);
    for (int i = 0; !aia && i < n; i++) {
        volatile uint8_t *r = plic + ENABLE(ctx) + irq[i] / 32 * 4;
        if (irq[i] > 0 && irq[i] < nirq)
            writel(readl(r) | 1u << (irq[i] % 32), r);
    }
}

void plic_resume(void)
{
    if (aia) {
        aia_resume();
        return;
    }
    for (int i = 1; i < nirq; i++)
        writel(1, plic + PRIORITY(i));
    writel(0, plic + THRESHOLD(ctx));
    for (int i = 0; i < nirq; i += 32)
        writel(~0u, plic + ENABLE(ctx) + i / 8);
    for (int i = 1; i < nirq; i++)      /* (one the kernel before had taken and not completed; only an enabled one can be) */
        writel((uint32_t)i, plic + CLAIM(ctx));
    for (int i = 0; i < nirq; i += 32)
        writel(kept[i / 32], plic + ENABLE(ctx) + i / 8);
}

void irq_edge(int irq)
{
    if (aia)
        aia_edge(irq);                  /* (the PLIC's gateways are the machine's own) */
}

void irq_mask(int irq)
{
    if (irq < 1 || irq >= nirq)
        return;
    if (aia) {
        aia_mask(irq);
        return;
    }
    volatile uint8_t *r = plic + ENABLE(ctx) + irq / 32 * 4;
    writel(readl(r) & ~(1u << (irq % 32)), r);
}

static int add(int irq, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    if (irq < 1 || (irq >= nirq && irq <= AIA_MSI))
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
    if (!left && irq >= 1 && irq < nirq)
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
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci) { (void)pci; return add((int)gsi, fn, 0, 0); }

int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    return add((int)gsi, fn_arg ? 0 : fn, fn_arg, arg);
}

void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg) { drop((int)gsi, fn_arg, arg); }

static int msi_new(void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    int irq = aia ? aia_msi_new() : -1;
    if (irq >= 0 && add(irq, fn, fn_arg, arg) < 0) {
        aia_msi_free(irq);
        irq = -1;
    }
    return irq;
}

int msi_alloc(void (*fn)(void)) { return msi_new(fn, 0, 0); }
int msi_alloc_arg(void (*fn)(void *), void *arg) { return msi_new(0, fn, arg); }

void msi_free(int vec)
{
    if (vec <= AIA_MSI)
        return;
    for (int i = 0; i < NLINE; i++)
        if (lines[i].irq == vec)
            lines[i] = (struct line){ 0, 0, 0, 0 };
    aia_msi_free(vec);
}

int msi_message(uint32_t dev, int irq, uint64_t *address, uint32_t *data)
{
    (void)dev;
    return aia && aia_message(irq, address, data) == 0 ? 0 : -ENOSYS;
}

/* where messages are written (0: there are none); their sender is not checked */
uint64_t msi_doorbell(void)
{
    return aia ? aia_doorbell() : 0;
}
int msi_checked(void) { return 0; }

static int run(int irq)                 /* 0: nobody's */
{
    counts[irq]++;
    random_add_interrupt(irq);
    int any = 0;
    for (int i = 0; i < NLINE; i++) {
        struct line l = lines[i];
        if (l.irq != irq)
            continue;
        any = 1;
        if (l.fn)
            l.fn();
        else if (l.fn_arg)
            l.fn_arg(l.arg);
    }
    return any;
}

void plic_handle(void)
{
    int irq;
    if (cpu_index() != 0)
        return;
    if (aia) {
        while ((irq = aia_take()) != 0) {
            if (irq < 0)
                continue;
            if (!run(irq) && irq < nirq)
                irq_mask(irq);
            aia_done(irq);
        }
        return;
    }
    if (!plic)
        return;
    while ((irq = (int)readl(plic + CLAIM(ctx))) != 0) {
        int any = irq < nirq && run(irq);
        writel((uint32_t)irq, plic + CLAIM(ctx));       /* (complete: taken only while the line is enabled) */
        if (!any && irq < nirq)
            irq_mask(irq);                  /* (nobody's: it would come again for ever) */
    }
}

/* ---- /proc/interrupts, /proc/stat's intr ---- */

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int i = 0; i < NIRQ; i++)
        t += counts[i];
    for (int c = 0; c < MAXCPU; c++)
        t += (uint64_t)own[c][IRQ_TIMER] + own[c][IRQ_SOFT];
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
    for (int i = 1; i < NIRQ; i++) {
        if (!counts[i])
            continue;
        APPEND("%3d:", i);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", c ? 0 : counts[i]);
        APPEND("  %s  device\n", !aia ? "PLIC" : i > AIA_MSI ? "IMSIC" : "APLIC");
    }
    static const struct { const char *tag, *name; int cause; } cpu[] = {
        { "TMR", "timer", IRQ_TIMER }, { "IPI", "messages between CPUs", IRQ_SOFT },
    };
    for (int k = 0; k < 2; k++) {
        APPEND("%s:", cpu[k].tag);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", own[c][cpu[k].cause]);
        APPEND("  %s\n", cpu[k].name);
    }
    return len;
}

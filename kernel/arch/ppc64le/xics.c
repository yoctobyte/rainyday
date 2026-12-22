/* Rainyday ppc64le: the interrupt controller as the hypervisor shows it (PAPR's
   XICS): which sources there are and to which CPU they go by RTAS, taking and
   ending one by hypervisor calls. A source has a number of up to 24 bits;
   the kernel's lines are small numbers for those in use (a PCI device's
   register has 8 bits for it), given out by irq_spec. All go to the first CPU.
   No messages (MSI) yet: a device's come only through RTAS, which wants to know
   the device before it gives a number. */
#include <stdint.h>
#include "asm/irq.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../random.h"
#include "../../lib/fdt.h"
#include "ppc64.h"

#define NLINES 128
#define NHAND  96
#define SOURCE_IPI 2
#define PRIO   5                        /* a device's; 4 a message between CPUs, 0xFF nothing */

static uint32_t source[NLINES];         /* line 0: none */
static uint8_t on[NLINES];
static uint32_t counts[NLINES], own[MAXCPU][2];
static struct hand {
    int line;
    void (*fn)(void);
    void (*fn_arg)(void *);
    void *arg;
} hands[NHAND];
static int set_xive, int_on, int_off;

void irq_count(int what) { own[cpu_index()][what]++; }

int irq_spec(const uint32_t *c, int n, int *level)
{
    *level = n > 1 && (c[1] & 1);
    if (!c[0])
        return -1;
    for (int i = 1; i < NLINES; i++) {
        if (!source[i])
            source[i] = c[0];
        if (source[i] == c[0])
            return i;
    }
    return -1;
}

static int turn(int line, int to)
{
    if (rtas_call(set_xive, 3, 1, 0, source[line], (uint32_t)cpus[0].id, to ? (uint32_t)PRIO : 0xFFu) != 0 ||
        rtas_call(to ? int_on : int_off, 1, 1, 0, source[line]) != 0)
        return -1;
    on[line] = (uint8_t)to;
    return 0;
}

static int add(int line, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    if (line < 1 || line >= NLINES || !source[line])
        return -1;
    for (int i = 0; i < NHAND; i++)
        if (!hands[i].line) {
            hands[i] = (struct hand){ line, fn, fn_arg, arg };
            if (on[line] || turn(line, 1) == 0)
                return 0;
            hands[i].line = 0;
            return -1;
        }
    return -1;
}

static void drop(int line, void (*fn_arg)(void *), void *arg)
{
    int left = 0;
    for (int i = 0; i < NHAND; i++) {
        if (hands[i].line == line && hands[i].fn_arg == fn_arg && hands[i].arg == arg)
            hands[i] = (struct hand){ 0, 0, 0, 0 };
        left += hands[i].line == line;
    }
    if (!left && line >= 1 && line < NLINES && on[line])
        turn(line, 0);
}

void irq_register(int irq, void (*fn)(void))
{
    for (int i = 0; i < NHAND; i++)
        if (irq && hands[i].line == irq && hands[i].fn == fn)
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

void irq_unmask(int irq)
{
    if (irq >= 1 && irq < NLINES && source[irq])
        turn(irq, 1);
}

int msi_alloc(void (*fn)(void)) { (void)fn; return -1; }
int msi_alloc_arg(void (*fn)(void *), void *arg) { (void)fn; (void)arg; return -1; }
void msi_free(int vec) { (void)vec; }

int msi_message(uint32_t dev, int irq, uint64_t *address, uint32_t *data)
{
    (void)dev; (void)irq; (void)address; (void)data;
    return -ENOSYS;
}

/* ---- one came ---- */

static void one(uint32_t src)
{
    int any = 0, line = 1;
    while (line < NLINES && source[line] != src)
        line++;
    if (line == NLINES)
        return;
    counts[line]++;
    random_add_interrupt(line);
    for (int i = 0; i < NHAND; i++) {
        struct hand h = hands[i];
        if (h.line != line)
            continue;
        any = 1;
        if (h.fn)
            h.fn();
        else if (h.fn_arg)
            h.fn_arg(h.arg);
    }
    if (!any)                           /* (nobody's: off, or it would come for ever) */
        turn(line, 0);
}

void xics_handle(void)
{
    uint64_t x[3];
    while (hcall(H_XIRR, 0xFF, 0, 0, 0, x) == 0 && (x[0] & 0xFFFFFF)) {
        uint32_t src = (uint32_t)x[0] & 0xFFFFFF;
        if (src == SOURCE_IPI) {
            irq_count(1);
            hcall(H_IPI, this_cpu->id, 0xFF, 0, 0, 0);  /* (taken: one that comes from here on is a new one) */
            ipi_handle();
        } else {
            one(src);
        }
        hcall(H_EOI, x[0] & 0xFFFFFFFF, 0, 0, 0, 0);    /* (its priority back; a line still up comes again) */
    }
}

void ipi_send(int cpu, int what)
{
    (void)what;                         /* (the receiver looks at what is asked of it) */
    __asm__ volatile ("sync" : : : "memory");
    hcall(H_IPI, cpus[cpu].id, 4, 0, 0, 0);
}

void xics_cpu_init(void)
{
    hcall(H_IPI, this_cpu->id, 0xFF, 0, 0, 0);
    hcall(H_CPPR, 0xFF, 0, 0, 0, 0);
}

int xics_init(void)
{
    set_xive = rtas_token("ibm,set-xive");
    int_on = rtas_token("ibm,int-on");
    int_off = rtas_token("ibm,int-off");
    if (set_xive < 0 || int_on < 0 || int_off < 0)
        return -1;
    xics_cpu_init();
    return 0;
}

/* ---- /proc/interrupts, /proc/stat's intr ---- */

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int i = 0; i < NLINES; i++)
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
    for (int i = 1; i < NLINES; i++) {
        if (!counts[i])
            continue;
        APPEND("%3d:", i);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", c ? 0 : counts[i]);
        APPEND("  XICS %u  device\n", source[i]);
    }
    static const char *const names[2][2] = { { "LOC", "timer" }, { "IPI", "messages between CPUs" } };
    for (int k = 0; k < 2; k++) {
        APPEND("%s:", names[k][0]);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", own[c][k]);
        APPEND("  %s\n", names[k][1]);
    }
    return len;
}

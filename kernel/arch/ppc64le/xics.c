/* Rainyday ppc64le: the interrupt controller as the hypervisor shows it (PAPR's
   XICS): which sources there are and to which CPU they go by RTAS, taking and
   ending one by hypervisor calls. A source has a number of up to 24 bits;
   the kernel's lines are small numbers for those in use (a PCI device's
   register has 8 bits for it), given out by irq_spec. All go to the first CPU.
   Messages (MSI) too are RTAS's: it wants to know the device before it gives a
   source, and tells the device itself what to write: msi_alloc gives a line
   without one, msi_message asks for it. */
#include <stdint.h>
#include "asm/irq.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../errno.h"
#include "../../kprintf.h"
#include "../../random.h"
#include "../../lib/fdt.h"
#include "../../dev/pci.h"
#include "asm/io.h"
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

/* ---- messages ---- */

#define NO_SOURCE 0xFFFFFFFFu           /* (a line of msi_alloc's, its device not known yet) */
static uint32_t msi_of[NLINES];         /* 1 + the function (bus, device, function) the line's messages are of; 0 none */
static int change_msi = -1, query_source = -1;

/* function 1: how many (0: none any more); 3 MSI's, 4 MSI-X's */
static int ask_msi(uint32_t rid, uint32_t function, uint32_t n, uint32_t *got)
{
    uint32_t out[3];                    /* how many, the sequence number, the kind */
    int r = rtas_call(change_msi, 6, 4, out, rid << 8, pci_buid_hi, pci_buid_lo, function, n, 1u);
    *got = r == 0 ? out[0] : 0;
    return r;
}

static int msi_new(void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    int line = 1, h = 0;
    while (line < NLINES && source[line])
        line++;
    while (h < NHAND && hands[h].line)
        h++;
    if (change_msi == -1 || query_source == -1 || line == NLINES || h == NHAND)
        return -1;
    source[line] = NO_SOURCE;
    msi_of[line] = 0;
    hands[h] = (struct hand){ line, fn, fn_arg, arg };
    return line;
}

int msi_alloc(void (*fn)(void)) { return msi_new(fn, 0, 0); }
int msi_alloc_arg(void (*fn)(void *), void *arg) { return msi_new(0, fn, arg); }

void msi_free(int line)
{
    uint32_t got;
    if (line < 1 || line >= NLINES || !source[line])
        return;
    for (int i = 0; i < NHAND; i++)
        if (hands[i].line == line)
            hands[i] = (struct hand){ 0, 0, 0, 0 };
    if (on[line])
        turn(line, 0);
    if (msi_of[line])
        ask_msi(msi_of[line] - 1, 1, 0, &got);
    source[line] = 0;
    msi_of[line] = 0;
}

/* a source for the line, the function's first message */
static int msi_ask(uint32_t rid, int line, int msix)
{
    uint32_t got, src[2];               /* (the source, whether it is a level) */
    if (ask_msi(rid, msix ? 4 : 3, 1, &got) != 0 || got < 1)
        return -1;
    msi_of[line] = rid + 1;
    if (rtas_call(query_source, 4, 3, src, rid << 8, pci_buid_hi, pci_buid_lo, 0u) != 0)
        return -1;
    source[line] = src[0];
    return 0;
}

/* RTAS has written the message into the device: read it there, for a caller
   that writes it itself. Which kind is wanted: dev/pci.c turns MSI-X's
   "all masked" on before it asks. */
int msi_message(uint32_t rid, int line, uint64_t *address, uint32_t *data)
{
    struct pci_dev d = { .bus = (uint8_t)(rid >> 8), .dev = (uint8_t)(rid >> 3 & 31), .fn = (uint8_t)(rid & 7) };
    int cap = pci_cap(&d, 0x05), x = pci_cap(&d, 0x11);
    int msix = x && (pci_read32(&d, (uint8_t)x) >> 30 & 1);
    if (line < 1 || line >= NLINES || source[line] != NO_SOURCE || (!msix && !cap))
        return -EINVAL;
    if (msi_ask(rid, line, msix) < 0)
        return -EIO;
    if (msix) {
        uint32_t table = pci_read32(&d, (uint8_t)(x + 4));
        volatile uint8_t *e = ioremap(pci_bar_addr(&d, table & 7) + (table & ~7u), 16);
        if (!e)
            return -ENOMEM;
        *address = readl(e) | (uint64_t)readl(e + 4) << 32;
        *data = readl(e + 8);
    } else {
        int wide = pci_read32(&d, (uint8_t)cap) >> 23 & 1;
        *address = pci_read32(&d, (uint8_t)(cap + 4)) | (wide ? (uint64_t)pci_read32(&d, (uint8_t)(cap + 8)) << 32 : 0);
        *data = pci_read32(&d, (uint8_t)(cap + (wide ? 12 : 8))) & 0xFFFF;
    }
    return turn(line, 1) == 0 ? 0 : -EIO;
}

/* ---- hibernation ---- */

void xics_suspend(void)
{
    for (int i = 1; i < NLINES; i++)
        if (on[i])
            rtas_call(int_off, 1, 1, 0, source[i]);
}

void xics_resume(void)
{
    for (int i = 1; i < NLINES; i++)
        if (on[i] && !msi_of[i])
            turn(i, 1);
}

/* the sources of messages are the firmware's to give, and the kernel that
   booted meanwhile had some for these devices: given back, and new ones
   asked for, which may have other numbers */
void xics_msi_resume(void)
{
    uint32_t got;
    for (int i = 1; i < NLINES; i++)
        if (msi_of[i])
            ask_msi(msi_of[i] - 1, 1, 0, &got);
    for (int i = 1; i < NLINES; i++) {
        if (!msi_of[i])
            continue;
        uint32_t rid = msi_of[i] - 1;
        struct pci_dev d = { .bus = (uint8_t)(rid >> 8), .dev = (uint8_t)(rid >> 3 & 31), .fn = (uint8_t)(rid & 7) };
        int x = pci_cap(&d, 0x11), was = on[i];
        if (msi_ask(rid, i, x && (pci_read32(&d, (uint8_t)x) >> 30 & 3)) < 0 || (was && turn(i, 1) < 0))
            kprintf("rainyday: hibernation: no messages from %02x:%02x.%x any more\n", d.bus, d.dev, d.fn);
    }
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
    change_msi = rtas_token("ibm,change-msi");
    query_source = rtas_token("ibm,query-interrupt-source-number");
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
        APPEND("  XICS%s %u  device\n", msi_of[i] ? "-MSI" : "", source[i]);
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

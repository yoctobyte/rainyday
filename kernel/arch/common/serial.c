/* Rainyday: the serial ports, as the device tree names them: ARM's PL011 and
   the PC's 8250 kind in memory (ns16550a and its many cousins) (ttyS0: the one /chosen's stdout-path means, else the first).
   The console from the first line on. Output is polled, input comes by
   interrupt. The loader set the line's speed; it is left so. */
#include <stdint.h>
#include "../../sysrq.h"
#include "../../console.h"
#include "../../fs.h"
#include "../../tty.h"
#include "../../mm.h"
#include "../../lib/fdt.h"
#include "asm/io.h"
#include "asm/irq.h"
#include "common.h"

#define DR      0x00                    /* data; on a read bit 10: a BREAK */
#define FR      0x18                    /* flags: bit 5 transmit full, bit 4 receive empty */
#define LCRH    0x2C
#define CR      0x30
#define IMSC    0x38
#define ICR     0x44

/* the 8250's, each 1 << shift bytes from the last, read and written width bytes at a time */
#define RBR     0                       /* received; written: to transmit */
#define IER     1                       /* interrupts: bit 0 received, 2 errors */
#define IIR     2                       /* which; written: the FIFOs */
#define LCR8    3                       /* the line: 3 is 8 bits; bit 7 the divisor's access */
#define MCR     4
#define LSR     5                       /* bit 0 received, 4 a BREAK, 5 room to transmit */

enum { PL011, UART8250 };
static const struct { const char *name; int kind; } known[] = {
    { "arm,pl011", PL011 }, { "ns16550a", UART8250 }, { "ns16550", UART8250 },
    { "snps,dw-apb-uart", UART8250 }, { "ns8250", UART8250 },
    { "brcm,bcm2835-aux-uart", UART8250 },
};
#define NKNOWN ((int)(sizeof known / sizeof known[0]))

static struct { volatile uint8_t *r; int node, stuck, kind, shift, width, irq_on; } ports[NSERIAL];
static int nports;

static uint32_t get8250(int k, int reg)
{
    volatile uint8_t *r = ports[k].r + ((uint32_t)reg << ports[k].shift);
    return ports[k].width == 4 ? readl(r) & 0xFF : readb(r);
}

static void put8250(int k, int reg, uint8_t v)
{
    volatile uint8_t *r = ports[k].r + ((uint32_t)reg << ports[k].shift);
    if (ports[k].width == 4)
        writel(v, r);
    else
        writeb(v, r);
}

static int room(int k)                  /* to transmit */
{
    return ports[k].kind == PL011 ? !(readl(ports[k].r + FR) & 1 << 5) : (get8250(k, LSR) & 1 << 5) != 0;
}

static void put(int k, uint8_t c)
{
    if (ports[k].kind == PL011)
        writel(c, ports[k].r + DR);
    else
        put8250(k, RBR, c);
}

/* a character received (bit 8: a BREAK instead); -1: none */
static int get(int k)
{
    if (ports[k].kind == PL011) {
        if (readl(ports[k].r + FR) & 1 << 4)
            return -1;
        uint32_t d = readl(ports[k].r + DR);
        return d >> 10 & 1 ? 0x100 : (int)(d & 0xFF);
    }
    uint32_t s = get8250(k, LSR);
    if (!(s & 1))
        return -1;
    uint32_t c = get8250(k, RBR);
    return s & 1 << 4 ? 0x100 : (int)c;
}

static void line_up(int k)
{
    volatile uint8_t *r = ports[k].r;
    if (ports[k].kind == PL011) {
        writel(0, r + IMSC);
        for (int i = 0; i < 1000000 && (readl(r + FR) & 1 << 3); i++)
            ;                                   /* (what the firmware said, out first) */
        writel(0, r + CR);                      /* (the line is set up while it is off) */
        writel(3 << 5 | 1 << 4, r + LCRH);      /* 8 bits, FIFOs */
        writel(1 << 9 | 1 << 8 | 1, r + CR);    /* receive, transmit, on */
    } else {
        put8250(k, IER, 0);
        put8250(k, LCR8, 3);                    /* 8 bits */
        put8250(k, IIR, 7);                     /* the FIFOs on, empty */
        put8250(k, MCR, 0xB);                   /* DTR, RTS, its interrupt let out */
    }
}

static void add(int node)
{
    uint64_t a, n;
    for (int k = 0; k < nports; k++)
        if (ports[k].node == node)
            return;
    int kind = -1;
    for (int i = 0; i < NKNOWN && kind < 0; i++)
        if (fdt_is(node, known[i].name))
            kind = known[i].kind;
    if (nports == NSERIAL || kind < 0 || fdt_reg(node, 0, &a, &n) < 0)
        return;
    volatile uint8_t *r = ioremap(a, n);
    if (!r)
        return;
    int k = nports++;
    ports[k].r = r;
    ports[k].node = node;
    ports[k].kind = kind;
    int words = fdt_is(node, "brcm,bcm2835-aux-uart");  /* (a Raspberry Pi's small one: its node does not say) */
    ports[k].shift = (int)fdt_u32(node, "reg-shift", words ? 2 : 0);
    ports[k].width = (int)fdt_u32(node, "reg-io-width", words ? 4 : 1);
    line_up(k);
}

void console_init(void)
{
    int l;
    if (dtb_init() < 0)
        return;                         /* (nowhere to say so) */
    const char *out = fdt_prop(fdt_path("/chosen"), "stdout-path", &l);
    if (out)
        add(fdt_path(out));
    for (int i = 0; i < NKNOWN; i++)
        for (int n = fdt_find(0, known[i].name); n >= 0; n = fdt_find(n, known[i].name))
            add(n);
}

int console_serial_present(int k)
{
    return k >= 0 && k < nports;
}

void console_serial_putc(int k, char c)
{
    if (!console_serial_present(k))
        return;
    /* (a bounded wait, as the PC's: a line may go nowhere) */
    int ready = 0;
    for (int i = 0; i < (ports[k].stuck ? 1 : 1000000) && !ready; i++)
        ready = room(k);
    ports[k].stuck = !ready;
    if (ready)
        put(k, (uint8_t)c);
}

void export_init(void)
{
}

void export_write(const void *buf, unsigned long n)
{
    const uint8_t *b = buf;
    for (unsigned long i = 0; i < n && nports > 1; i++) {
        while (!room(1))
            ;
        put(1, b[i]);
    }
}

/* the kernel's messages: console 1 */
void console_putc(char c)
{
    if (c == '\n')
        console_putc('\r');
    tty_cons_putc(1, c);
}

void console_write(const char *s)
{
    while (*s)
        console_putc(*s++);
}

void console_putraw(char c)
{
    tty_cons_putc(1, c);
}

static void port_input(void *arg)
{
    int k = (int)(uintptr_t)arg, d;
    if (ports[k].kind == PL011)
        writel(0x7FF, ports[k].r + ICR);
    else
        (void)get8250(k, IIR);
    while ((d = get(k)) >= 0) {
        int brk = d >> 8;
        char c = brk ? 0 : (char)d;
        if (!sysrq_serial(k, brk, c))   /* (a BREAK; then SysRq's key) */
            tty_serial_input(k, c);
    }
}

static void input_on(int k)
{
    if (ports[k].kind == PL011)
        writel(1 << 4 | 1 << 6, ports[k].r + IMSC); /* received, and received a while ago */
    else
        put8250(k, IER, 5);             /* (without bit 2 a BCM2835's small port says nothing of what it receives) */
}

void console_irq_enable(void)
{
    for (int k = 0; k < nports; k++) {
        int level, irq = fdt_irq(ports[k].node, 0, &level);
        if (irq < 0 || irq_register_arg(irq, port_input, (void *)(uintptr_t)k) != 0)
            continue;
        ports[k].irq_on = 1;
        input_on(k);
    }
}

void console_irq(void)
{
}

/* (what wakes it is lost: serial_resume sets the port up anew) */
int serial_wake(int *irq, int max)
{
    int n = 0, len, level;
    for (int k = 0; k < nports && n < max; k++)
        if (ports[k].irq_on && fdt_prop(ports[k].node, "wakeup-source", &len))
            irq[n++] = fdt_irq(ports[k].node, 0, &level);
    return n;
}

/* the machine was off (the speed is as the firmware, or the reset, left it) */
void serial_resume(void)
{
    for (int k = 0; k < nports; k++) {
        line_up(k);
        if (ports[k].irq_on)
            input_on(k);
    }
}

/* Rainyday aarch64: the serial ports: ARM's PL011 UARTs, as the device tree
   names them (ttyS0: the one /chosen's stdout-path means, else the first).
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
#include "arm64.h"

#define DR      0x00                    /* data; on a read bit 10: a BREAK */
#define FR      0x18                    /* flags: bit 5 transmit full, bit 4 receive empty */
#define LCRH    0x2C
#define CR      0x30
#define IMSC    0x38
#define ICR     0x44

static struct { volatile uint8_t *r; int node, stuck; } ports[NSERIAL];
static int nports;

static void add(int node)
{
    uint64_t a, n;
    for (int k = 0; k < nports; k++)
        if (ports[k].node == node)
            return;
    if (nports == NSERIAL || !fdt_is(node, "arm,pl011") || fdt_reg(node, 0, &a, &n) < 0)
        return;
    volatile uint8_t *r = ioremap(a, n);
    if (!r)
        return;
    writel(0, r + IMSC);
    writel(3 << 5 | 1 << 4, r + LCRH);  /* 8 bits, FIFOs */
    writel(1 << 9 | 1 << 8 | 1, r + CR);        /* receive, transmit, on */
    ports[nports].r = r;
    ports[nports++].node = node;
}

void console_init(void)
{
    int l;
    if (dtb_init() < 0)
        return;                         /* (nowhere to say so) */
    const char *out = fdt_prop(fdt_path("/chosen"), "stdout-path", &l);
    if (out)
        add(fdt_path(out));
    for (int n = fdt_find(0, "arm,pl011"); n >= 0; n = fdt_find(n, "arm,pl011"))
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
        ready = !(readl(ports[k].r + FR) & 1 << 5);
    ports[k].stuck = !ready;
    if (ready)
        writel((uint8_t)c, ports[k].r + DR);
}

void export_init(void)
{
}

void export_write(const void *buf, unsigned long n)
{
    const uint8_t *b = buf;
    for (unsigned long i = 0; i < n && nports > 1; i++) {
        while (readl(ports[1].r + FR) & 1 << 5)
            ;
        writel(b[i], ports[1].r + DR);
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
    int k = (int)(uintptr_t)arg;
    writel(0x7FF, ports[k].r + ICR);
    while (!(readl(ports[k].r + FR) & 1 << 4)) {
        uint32_t d = readl(ports[k].r + DR);
        int brk = (d >> 10) & 1;
        char c = brk ? 0 : (char)d;
        if (!sysrq_serial(k, brk, c))   /* (a BREAK; then SysRq's key) */
            tty_serial_input(k, c);
    }
}

void console_irq_enable(void)
{
    for (int k = 0; k < nports; k++) {
        int level, irq = fdt_irq(ports[k].node, 0, &level);
        if (irq >= 0 && irq_register_arg(irq, port_input, (void *)(uintptr_t)k) == 0)
            writel(1 << 4 | 1 << 6, ports[k].r + IMSC); /* received, and received a while ago */
    }
}

void console_irq(void)
{
}

void serial_resume(void)
{
}

/* Rainyday ppc64le: the hypervisor's terminals (PAPR's "hvterm1"), ttyS0 on:
   up to 16 characters a call. The console from the first line on; input
   comes by interrupt. */
#include <stdint.h>
#include "../../sysrq.h"
#include "../../console.h"
#include "../../fs.h"
#include "../../tty.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "asm/io.h"
#include "asm/irq.h"
#include "ppc64.h"

static struct { uint64_t unit; int node, stuck; } ports[NSERIAL];
static int nports;

static int put(int k, char c)           /* 0; -1: no room now */
{
    return hcall(H_PUT_TERM_CHAR, ports[k].unit, 1, (uint64_t)(uint8_t)c << 56, 0, 0) == 0 ? 0 : -1;
}

void console_init(void)
{
    if (dtb_init() < 0)
        return;                         /* (nowhere to say so) */
    for (int n = fdt_find(0, "hvterm1"); n >= 0 && nports < NSERIAL; n = fdt_find(n, "hvterm1")) {
        ports[nports].unit = fdt_u32(n, "reg", 0);
        ports[nports++].node = n;
    }
}

int console_serial_present(int k)
{
    return k >= 0 && k < nports;
}

void console_serial_putc(int k, char c)
{
    if (!console_serial_present(k))
        return;
    int r = -1;                         /* (a bounded wait: a line may go nowhere) */
    for (int i = 0; i < (ports[k].stuck ? 1 : 100000) && r < 0; i++)
        r = put(k, c);
    ports[k].stuck = r < 0;
}

void export_init(void)
{
}

void export_write(const void *buf, unsigned long n)
{
    const char *b = buf;
    for (unsigned long i = 0; i < n && nports > 1; i++)
        while (put(1, b[i]) < 0)
            ;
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
    uint64_t got[3];
    while (hcall(H_GET_TERM_CHAR, ports[k].unit, 0, 0, 0, got) == 0 && got[0] && got[0] <= 16)
        for (uint64_t i = 0; i < got[0]; i++) {
            char c = (char)(got[1 + i / 8] >> (56 - i % 8 * 8));
            if (!sysrq_serial(k, 0, c))
                tty_serial_input(k, c);
        }
}

#define H_VIO_SIGNAL 0x104

void console_irq_enable(void)
{
    for (int k = 0; k < nports; k++) {
        uint32_t c[2];
        int l, level;
        const uint8_t *p = fdt_prop(ports[k].node, "interrupts", &l);
        if (!p || l < 8)
            continue;
        c[0] = (uint32_t)fdt_cells(p, 1);
        c[1] = (uint32_t)fdt_cells(p + 4, 1);
        int irq = irq_spec(c, 2, &level);
        if (irq > 0 && irq_register_arg(irq, port_input, (void *)(uintptr_t)k) == 0) {
            hcall(H_VIO_SIGNAL, ports[k].unit, 1, 0, 0, 0);
            port_input((void *)(uintptr_t)k);   /* (what came before) */
        }
    }
}

void console_irq(void)
{
}

void serial_resume(void)
{
    for (int k = 0; k < nports; k++)
        hcall(H_VIO_SIGNAL, ports[k].unit, 1, 0, 0, 0);
}

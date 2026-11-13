/* Gibux x86-64: 16550 UART on COM1, polled. */
#include "io.h"
#include "../../console.h"
#include "../../fs.h"
#include "../../tty.h"
#include "screen.h"

#define COM1 0x3F8
#define COM2 0x2F8

static void uart_init(uint16_t port)
{
    outb(port + 1, 0x00);   /* no interrupts */
    outb(port + 3, 0x80);   /* DLAB on */
    outb(port + 0, 0x01);   /* divisor 1: 115200 baud */
    outb(port + 1, 0x00);
    outb(port + 3, 0x03);   /* 8N1, DLAB off */
    outb(port + 2, 0xC7);   /* FIFO on, cleared, 14-byte threshold */
}

static void uart_putc(uint16_t port, uint8_t c)
{
    while ((inb(port + 5) & 0x20) == 0)   /* wait for an empty transmit register */
        ;
    outb(port, c);
}

void console_init(void)
{
    uart_init(COM1);
}

void export_init(void)
{
    uart_init(COM2);
}

void export_write(const void *buf, unsigned long n)
{
    const uint8_t *b = buf;
    for (unsigned long i = 0; i < n; i++)
        uart_putc(COM2, b[i]);
}

void console_putc(char c)
{
    if (c == '\n')
        console_putc('\r');
    uart_putc(COM1, (uint8_t)c);
    screen_putc(c);
}

void console_write(const char *s)
{
    while (*s)
        console_putc(*s++);
}

void console_putraw(char c)
{
    uart_putc(COM1, (uint8_t)c);
    screen_putc(c);
}

void console_irq_enable(void)
{
    outb(COM1 + 4, 0x0B);   /* DTR, RTS, OUT2 (OUT2 gates the IRQ line) */
    outb(COM1 + 1, 0x01);   /* interrupt on received data */
}

void console_irq(void)
{
    while (inb(COM1 + 5) & 0x01)
        tty_input(&console_tty, (char)inb(COM1));
}

/* Gibux x86-64: 16550 UART on COM1, polled. */
#include "io.h"
#include "../../console.h"

#define COM1 0x3F8

void console_init(void)
{
    outb(COM1 + 1, 0x00);   /* no interrupts */
    outb(COM1 + 3, 0x80);   /* DLAB on */
    outb(COM1 + 0, 0x01);   /* divisor 1: 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);   /* 8N1, DLAB off */
    outb(COM1 + 2, 0xC7);   /* FIFO on, cleared, 14-byte threshold */
}

void console_putc(char c)
{
    if (c == '\n')
        console_putc('\r');
    while ((inb(COM1 + 5) & 0x20) == 0)   /* wait for an empty transmit register */
        ;
    outb(COM1, (uint8_t)c);
}

void console_write(const char *s)
{
    while (*s)
        console_putc(*s++);
}

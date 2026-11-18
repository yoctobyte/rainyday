/* Rainyday Xtensa (ESP32-S3): the console on UART0, as the bootloader left it
   (115200 8N1 on a board). 32-bit register accesses only. */
#include <stdint.h>
#include "asm/io.h"
#include "../../console.h"
#include "../../tty.h"

#define UART0           0x60000000u
#define UART_FIFO       (UART0 + 0x00)
#define UART_INT_RAW    (UART0 + 0x04)
#define UART_INT_ENA    (UART0 + 0x0C)
#define UART_INT_CLR    (UART0 + 0x10)
#define UART_STATUS     (UART0 + 0x1C)
#define TXFIFO_CNT(s)   (((s) >> 16) & 0x3FF)
#define RXFIFO_CNT(s)   ((s) & 0x3FF)
#define TXFIFO_SIZE     128
#define INT_RXFIFO_FULL (1u << 0)
#define INT_RXFIFO_TOUT (1u << 8)

static void uart_putc(uint8_t c)
{
    while (TXFIFO_CNT(readl(REG(UART_STATUS))) >= TXFIFO_SIZE - 1)
        ;
    writel(c, REG(UART_FIFO));
}

void console_init(void)
{
}

/* the kernel's messages: console 1 (tty.c sends them to the UART when
   it is attached there, as it is by default) */
void console_putc(char c)
{
    if (c == '\n')
        tty_cons_putc(1, '\r');
    tty_cons_putc(1, c);
}

int console_serial_present(int k)       /* UART0 only */
{
    return k == 0;
}

void console_serial_putc(int k, char c)
{
    if (k == 0)
        uart_putc((uint8_t)c);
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

void console_irq_enable(void)
{
    writel(INT_RXFIFO_FULL | INT_RXFIFO_TOUT, REG(UART_INT_CLR));
    writel(INT_RXFIFO_FULL | INT_RXFIFO_TOUT, REG(UART_INT_ENA));
}

/* what arrived (from the receive interrupt, or polled by the tick) */
void console_irq(void)
{
    while (RXFIFO_CNT(readl(REG(UART_STATUS))))
        tty_serial_input(0, (char)(readl(REG(UART_FIFO)) & 0xFF));
    writel(INT_RXFIFO_FULL | INT_RXFIFO_TOUT, REG(UART_INT_CLR));
}

/* no second line to export over */
void export_init(void)
{
}

void export_write(const void *buf, unsigned long n)
{
    (void)buf; (void)n;
}

/* Rainyday x86-64: the 16550 UARTs, COM1..COM4 (ttyS0..3). COM1 is the
   console's line and always used; the others when one answers at boot.
   Output is polled; input comes by interrupt (COM1, COM3: IRQ 4; COM2,
   COM4: IRQ 3) and goes to the console the port is attached to (tty.c).
   COM2 is also the export line (main.c), while a file is exported. */
#include "../../sysrq.h"
#include "asm/io.h"
#include "../../console.h"
#include "../../fs.h"
#include "../../tty.h"
#include "asm/irq.h"

#define COM1 0x3F8
#define COM2 0x2F8

static const uint16_t ports[NSERIAL] = { 0x3F8, 0x2F8, 0x3E8, 0x2E8 };
static int present = 1;                 /* bit k: port k is there (COM1 taken as there) */

static void uart_init(uint16_t port)
{
    outb(port + 1, 0x00);   /* no interrupts */
    outb(port + 3, 0x80);   /* DLAB on */
    outb(port + 0, 0x01);   /* divisor 1: 115200 baud */
    outb(port + 1, 0x00);
    outb(port + 3, 0x03);   /* 8N1, DLAB off */
    outb(port + 2, 0xC7);   /* FIFO on, cleared, 14-byte threshold */
}

/* wait for an empty transmit register. A console's line may go nowhere:
   a VirtualBox serial port set up as a socket nobody has connected to
   never empties, and the machine would stop at its first message. So a
   console's port waits a bounded time (some 100000 reads of the status,
   tens of milliseconds) and, once one character has had to be dropped,
   stops waiting until the line empties again. The export (COM2, export=)
   must not lose anything, and always waits. */
static int stuck[NSERIAL];

/* a BREAK seen by any read of the line status (reading it clears the bit, the transmit wait's too): kept until
   the NUL it came with is taken. (The bit is set at once, while bytes before that NUL may still wait in the
   FIFO: a key typed just before the BREAK is not it; QEMU's is so, while output stalls the console) */
static uint8_t brk_seen[NSERIAL];

static uint8_t port_lsr(int k)
{
    uint8_t l = inb(ports[k] + 5);
    brk_seen[k] |= l & 0x10;
    return l;
}

static void port_putc(int k, uint8_t c)
{
    uint16_t port = ports[k];
    int ready = 0;
    for (int i = 0; i < (stuck[k] ? 1 : 100000) && !ready; i++)
        ready = (port_lsr(k) & 0x20) != 0;
    stuck[k] = !ready;
    if (ready)
        outb(port, c);
}

static void export_putc(uint8_t c)
{
    while ((port_lsr(1) & 0x20) == 0)   /* (COM2: ports[1]) */
        ;
    outb(COM2, c);
}

/* a UART is there when its scratch register keeps what is written */
static int probe(uint16_t port)
{
    outb(port + 7, 0x5A);
    if (inb(port + 7) != 0x5A)
        return 0;
    outb(port + 7, 0xA5);
    return inb(port + 7) == 0xA5;
}

void console_init(void)
{
    uart_init(COM1);
    for (int k = 1; k < NSERIAL; k++)
        if (probe(ports[k])) {
            uart_init(ports[k]);
            present |= 1 << k;
        }
}

int console_serial_present(int k)
{
    return k >= 0 && k < NSERIAL && (present >> k & 1);
}

void console_serial_putc(int k, char c)
{
    if (console_serial_present(k))
        port_putc(k, (uint8_t)c);
}

void export_init(void)
{
    uart_init(COM2);
}

void export_write(const void *buf, unsigned long n)
{
    const uint8_t *b = buf;
    for (unsigned long i = 0; i < n; i++)
        export_putc(b[i]);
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

static void port_input(int k)
{
    if (!console_serial_present(k))
        return;
    while (port_lsr(k) & 0x01) {
        char c = (char)inb(ports[k]);
        int brk = !c && brk_seen[k];    /* (a BREAK's NUL: port_lsr kept the bit, 4) */
        if (!c)
            brk_seen[k] = 0;
        if (!sysrq_serial(k, brk, c))   /* (a BREAK; then SysRq's key) */
            tty_serial_input(k, c);
    }
}

static void irq3(void)                  /* COM2, COM4 */
{
    port_input(1);
    port_input(3);
}

void console_irq_enable(void)
{
    for (int k = 0; k < NSERIAL; k++)
        if (console_serial_present(k)) {
            outb(ports[k] + 4, 0x0B);   /* DTR, RTS, OUT2 (OUT2 gates the IRQ line) */
            outb(ports[k] + 1, 0x01);   /* interrupt on received data */
        }
    if (present & (1 << 1 | 1 << 3))
        irq_register(3, irq3);
}

/* after S3: the ports set up again, their receive interrupts on */
void serial_resume(void)
{
    for (int k = 0; k < NSERIAL; k++)
        if (present & (1 << k)) {
            uart_init(ports[k]);
            outb(ports[k] + 4, 0x0B);
            outb(ports[k] + 1, 0x01);
        }
}

void console_irq(void)                  /* IRQ 4: COM1, COM3 */
{
    port_input(0);
    port_input(2);
}

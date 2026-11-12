/* Gibux: the console every arch provides. */
#ifndef GIBUX_CONSOLE_H
#define GIBUX_CONSOLE_H

void console_init(void);
void console_putc(char c);
void console_write(const char *s);
void console_putraw(char c);            /* no newline translation */
void console_irq_enable(void);          /* receive interrupts: tty_input() */
void console_irq(void);                 /* the receive interrupt handler */

/* A second serial line for raw bytes out of the machine (QEMU: the second
   -serial option); the kernel exports a file over it at shutdown. */
void export_init(void);
void export_write(const void *buf, unsigned long n);

#endif

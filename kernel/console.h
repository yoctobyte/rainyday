/* Gibux: the console every arch provides. */
#ifndef GIBUX_CONSOLE_H
#define GIBUX_CONSOLE_H

void console_init(void);
void console_putc(char c);
void console_write(const char *s);
void console_putraw(char c);            /* no newline translation */
void console_irq_enable(void);          /* receive interrupts: tty_input() */
void console_irq(void);                 /* the receive interrupt handler */

/* The text console on the screen (KDSETMODE): off while a program draws
   on the framebuffer. Without a screen unit, nothing to switch. */
#include "config.h"
#ifdef CONFIG_SCREEN
void screen_set_graphics(int on);
int screen_graphics(void);
#else
static inline void screen_set_graphics(int on) { (void)on; }
static inline int screen_graphics(void) { return 0; }
#endif

/* A second serial line for raw bytes out of the machine (QEMU: the second
   -serial option); the kernel exports a file over it at shutdown. */
void export_init(void);
void export_write(const void *buf, unsigned long n);

#endif

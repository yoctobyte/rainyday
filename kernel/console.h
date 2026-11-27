/* Rainyday: the console every arch provides. */
#ifndef RAINYDAY_CONSOLE_H
#define RAINYDAY_CONSOLE_H

void console_init(void);
void console_putc(char c);
void console_write(const char *s);
void console_putraw(char c);            /* no newline translation */
void console_irq_enable(void);          /* receive interrupts: tty_serial_input() */
void serial_resume(void);               /* after S3: the ports and their interrupts again */
void console_irq(void);                 /* the receive interrupt handler */

/* The endpoints consoles are shown on (tty.c): serial port k (0: ttyS0,
   always there) and the screen. */
int console_serial_present(int k);
void console_serial_putc(int k, char c);        /* raw */

/* The screen keeps each console's text; it shows one (screen_show), and
   draws nothing of it while a program draws there (KDSETMODE). Without a
   screen unit: nothing. */
#include <stdint.h>
#include "config.h"
#ifdef CONFIG_SCREEN
int console_screen_present(void);
void screen_vt_putc(int n, char c);
void screen_show(int n);
void screen_set_graphics(int n, int on);
void screen_winsize(uint16_t ws[4]);   /* rows, columns, pixels (unchanged without a screen) */
/* the device whose memory [pa, pa+len) is was given to a userland driver
   (the device gate): if the screen is there, the kernel stops drawing on
   it for good (the driver owns that memory now: a GPU's VRAM holds its
   own objects, its GART among them) */
void screen_gated(uint64_t pa, uint64_t len);
/* that device back from the gate (its driver gave up): the console on the
   loader's screen again, if it was there and nothing else drew since */
void screen_ungated(uint64_t pa, uint64_t len);
/* the console on a display driver's buffer at pa (32 bits a pixel): 0, or
   -1 (the screen is in use, or the format is not one it draws); detach:
   that driver went */
int screen_attach(uint64_t pa, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp);
void screen_detach(uint64_t pa);
int screen_attach_va(void *va, uint64_t id, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp);
int screen_drawn(void);                 /* drawn on since last asked */
#else
static inline int screen_attach(uint64_t pa, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp)
{ (void)pa; (void)w; (void)h; (void)pitch; (void)bpp; return -1; }
static inline void screen_detach(uint64_t pa) { (void)pa; }
static inline int screen_attach_va(void *va, uint64_t id, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp)
{ (void)va; (void)id; (void)w; (void)h; (void)pitch; (void)bpp; return -1; }
static inline int screen_drawn(void) { return 0; }
static inline void screen_gated(uint64_t pa, uint64_t len) { (void)pa; (void)len; }
static inline void screen_ungated(uint64_t pa, uint64_t len) { (void)pa; (void)len; }
static inline int console_screen_present(void) { return 0; }
static inline void screen_vt_putc(int n, char c) { (void)n; (void)c; }
static inline void screen_show(int n) { (void)n; }
static inline void screen_set_graphics(int n, int on) { (void)n; (void)on; }
static inline void screen_winsize(uint16_t ws[4]) { (void)ws; }
#endif

/* A second serial line for raw bytes out of the machine (QEMU: the second
   -serial option); the kernel exports a file over it at shutdown. */
void export_init(void);
void export_write(const void *buf, unsigned long n);

#endif

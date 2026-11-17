/* Nilix x86-64: the console on the screen (screen.c) and the keyboard
   that types into it (kbd.c). */
#ifndef NILIX_SCREEN_H
#define NILIX_SCREEN_H

#include "config.h"

#ifdef CONFIG_SCREEN
void screen_init(void);                 /* after boot_read: the loader's framebuffer or text screen */
void screen_putc(char c);
int screen_active(void);
void kbd_init(void);                    /* after irq_init: the PS/2 keyboard, if there is one */

#else
static inline void screen_init(void) {}
static inline void screen_putc(char c) { (void)c; }
static inline int screen_active(void) { return 0; }
static inline void kbd_init(void) {}
#endif

#endif

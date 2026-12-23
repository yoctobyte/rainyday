/* Rainyday: the console on the screen (screen.c) and the keyboards that type
   into it (keys.c; x86-64's PS/2 one: its kbd.c). */
#ifndef RAINYDAY_SCREEN_H
#define RAINYDAY_SCREEN_H

#include <stdint.h>
#include "config.h"

#ifdef CONFIG_SCREEN
void screen_init(void);                 /* after boot_read: the loader's framebuffer or text screen */
int screen_active(void);
void screen_text_cursor(uint16_t pos);  /* the arch's: a text screen's cursor (a PC's; elsewhere there is none) */
struct input_dev;
void console_keys(void);                /* keys.c: every keyboard types into the console from here on */
extern struct input_dev *scancode_kbd;  /* a keyboard whose driver types K_RAW's scan codes itself, or 0 */
int key_from_e0(unsigned sc);           /* scan code set 1's E0 codes, 0x1C..0x5D, as Linux key codes; 0: none */
void kbd_init(void);                    /* after irq_init: the PS/2 keyboard, if there is one */
void kbd_resume(void);                  /* after S3: its controller again */

#else
static inline void screen_init(void) {}
static inline int screen_active(void) { return 0; }
static inline void console_keys(void) {}
static inline void kbd_init(void) {}
static inline void kbd_resume(void) {}
#endif

#endif

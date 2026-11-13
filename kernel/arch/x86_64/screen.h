/* Gibux x86-64: the console on the screen (screen.c) and the keyboard
   that types into it (kbd.c). */
#ifndef GIBUX_SCREEN_H
#define GIBUX_SCREEN_H

void screen_init(void);                 /* after boot_read: the loader's framebuffer or text screen */
void screen_putc(char c);
int screen_active(void);
void kbd_init(void);                    /* after irq_init: the PS/2 keyboard, if there is one */

#endif

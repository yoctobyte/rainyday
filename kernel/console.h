/* Gibux: the console every arch provides. */
#ifndef GIBUX_CONSOLE_H
#define GIBUX_CONSOLE_H

void console_init(void);
void console_putc(char c);
void console_write(const char *s);

#endif

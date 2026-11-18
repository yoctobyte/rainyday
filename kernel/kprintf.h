/* Rainyday: kernel printf to the console. %c %s %d %i %u %x %X %p %%, with the
   l/ll length, '-' (left, for %s), '#' (0x prefix), '0' padding and a field width. */
#ifndef RAINYDAY_KPRINTF_H
#define RAINYDAY_KPRINTF_H

#include <stdarg.h>
#include <stddef.h>

void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kvprintf(const char *fmt, va_list ap);
/* into buf (always NUL-terminated); returns the length it wanted */
int ksnprintf(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

#endif

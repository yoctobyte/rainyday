/* Rainyday: kernel printf to the console. %c %s %d %i %u %x %X %p %%, with the
   l/ll length, '-' (left, for %s), '#' (0x prefix), '0' padding and a field width. */
#ifndef RAINYDAY_KPRINTF_H
#define RAINYDAY_KPRINTF_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kvprintf(const char *fmt, va_list ap);
/* into buf (always NUL-terminated); returns the length it wanted */
int ksnprintf(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
/* before a message a process can cause (a fault, an unknown system call):
   1 to print it. At most 10 in 5 s, as Linux's printk_ratelimit; the rest
   counted and the count said with the next one let through. A console is
   slow (a serial line: ~10 KB/s): unlimited, any process could keep the
   kernel writing it (ticket 0055: the fuzzer did). */
int kprintf_ratelimit(void);

/* /dev/kmsg: the log by records, Linux's "prio,seq,usec,flags;text\n".
   A reader's place is a byte position and the record number there */
void klog_first(uint64_t *pos, uint64_t *seq);  /* the oldest whole record kept */
void klog_end(uint64_t *pos, uint64_t *seq);    /* past the newest */
/* the record at *pos into out (n bytes): its length, 0 none yet, -EPIPE
   overwritten (moved to the oldest), -EINVAL n too small */
long klog_record(uint64_t *pos, uint64_t *seq, char *out, size_t n);
void klog_inject(const char *s, size_t n);
size_t klog_raw(uint64_t *pos, char *dst, size_t n, uint64_t *lost);   /* the raw bytes from *pos on */
void logtty_kick(void);                         /* (tty.c) a line more for the USB serial console */      /* a write: "<N>text", one record per line */
int klog_grew(void);                            /* new since asked last (the tick wakes pollers) */

#endif

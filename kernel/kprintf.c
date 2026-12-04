/* Rainyday: printf for the kernel, to the console or into a buffer. What
   goes to the console is also kept in the kernel log (dmesg). */
#include <stdint.h>
#include <stddef.h>
#include "kprintf.h"
#include "console.h"
#include "config.h"

/* ---- the kernel log: a ring of lines, each "<6>[secs.usecs] text" ---- */

#define LOG_SIZE CONFIG_LOG_SIZE     /* the profile's size (Makefile default 64 KiB) */
static char log_buf[LOG_SIZE];
static uint64_t log_head, log_tail;     /* bytes ever written; the oldest kept */
static uint64_t log_read;               /* syslog(READ)'s position */
static int log_midline;
extern volatile uint64_t ticks;

static void log_byte(char c)
{
    log_buf[log_head % LOG_SIZE] = c;
    log_head++;
    if (log_head - log_tail > LOG_SIZE)
        log_tail = log_head - LOG_SIZE;
    if (log_read < log_tail)
        log_read = log_tail;
}

static void log_putc(char c)
{
    if (!log_midline) {
        char stamp[40];
        uint64_t t = ticks;             /* 100 Hz */
        int n = ksnprintf(stamp, sizeof stamp, "<6>[%5llu.%06llu] ", t / 100, (t % 100) * 10000);
        for (int i = 0; i < n; i++)
            log_byte(stamp[i]);
        log_midline = 1;
    }
    log_byte(c);
    if (c == '\n')
        log_midline = 0;
}

/* copy out up to n bytes of the log: from the start of what is kept
   (all), or from the reader's place, consuming (all == 0) */
size_t klog_copy(char *dst, size_t n, int all)
{
    uint64_t from = all ? log_tail : log_read;
    if (all && log_head - from > n)
        from = log_head - n;            /* READ_ALL: the newest n bytes */
    size_t k = 0;
    while (from < log_head && k < n)
        dst[k++] = log_buf[from++ % LOG_SIZE];
    if (!all)
        log_read = from;
    return k;
}

size_t klog_unread(void)
{
    return (size_t)(log_head - log_read);
}

void klog_clear(void)
{
    log_tail = log_read = log_head;
}

struct sink {
    char *buf;                  /* NULL: the console */
    size_t cap, len;
};

static void put(struct sink *s, char c)
{
    if (!s->buf) {
        console_putc(c);
        log_putc(c);
    }
    else if (s->len + 1 < s->cap)
        s->buf[s->len] = c;
    s->len++;
}

/* base 16 with upper: A-F; left: padded on the right, with spaces */
static void put_unsigned(struct sink *s, uint64_t v, unsigned base, int width, char pad, int upper,
                         int left)
{
    char buf[24];
    int n = 0;
    do {
        unsigned d = v % base;
        buf[n++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10);
        v /= base;
    } while (v);
    int digits = n;
    if (!left)
        while (width-- > n)
            put(s, pad);
    while (n)
        put(s, buf[--n]);
    if (left)
        while (width-- > digits)
            put(s, ' ');
}

static void format(struct sink *s, const char *fmt, va_list ap)
{
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            put(s, *fmt);
            continue;
        }
        fmt++;
        int alt = 0, width = 0, longs = 0, left = 0;
        char pad = ' ';
        if (*fmt == '-') { left = 1; fmt++; }
        if (*fmt == '#') { alt = 1; fmt++; }
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') { longs++; fmt++; }      /* l: long; ll: long long (64 bits) */

        switch (*fmt) {
        case 'c':
            put(s, (char)va_arg(ap, int));
            break;
        case 's': {
            const char *str = va_arg(ap, const char *);
            if (!str)
                str = "(null)";
            int n = 0;
            while (str[n])
                n++;
            if (!left)
                for (int i = n; i < width; i++)
                    put(s, ' ');
            for (int i = 0; i < n; i++)
                put(s, str[i]);
            if (left)
                for (int i = n; i < width; i++)
                    put(s, ' ');
            break;
        }
        case 'd':
        case 'i': {
            int64_t v = longs >= 2 ? va_arg(ap, int64_t) : longs ? va_arg(ap, long) : va_arg(ap, int);
            if (v < 0) {
                /* space padding goes before the sign ("   -1"), zeros after it ("-0001") */
                if (!left && pad == ' ') {
                    int digits = 1;
                    for (uint64_t m = (uint64_t)-v; m >= 10; m /= 10)
                        digits++;
                    while (width-- > digits + 1)
                        put(s, ' ');
                    width = 0;
                }
                put(s, '-');
                put_unsigned(s, (uint64_t)-v, 10, width ? width - 1 : 0, pad, 0, left);
            } else {
                put_unsigned(s, (uint64_t)v, 10, width, pad, 0, left);
            }
            break;
        }
        case 'u':
            put_unsigned(s, longs >= 2 ? va_arg(ap, uint64_t) : longs ? va_arg(ap, unsigned long) : va_arg(ap, unsigned),
                         10, width, pad, 0, left);
            break;
        case 'x':
        case 'X':
        case 'p': {
            uint64_t v = *fmt == 'p' ? (uint64_t)(uintptr_t)va_arg(ap, void *)
                       : longs >= 2 ? va_arg(ap, uint64_t) : longs ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            if (alt || *fmt == 'p') {
                put(s, '0');
                put(s, 'x');
                width = width > 2 ? width - 2 : 0;
            }
            put_unsigned(s, v, 16, width, pad, *fmt == 'X', left);
            break;
        }
        case '%':
            put(s, '%');
            break;
        default:
            put(s, '%');
            put(s, *fmt);
            break;
        }
    }
}

void kvprintf(const char *fmt, va_list ap)
{
    struct sink s = { 0, 0, 0 };
    format(&s, fmt, ap);
}

int kprintf_ratelimit(void)
{
    static uint64_t start;
    static unsigned printed, missed;
    uint64_t t = ticks;
    if (!start || t - start >= 500) {   /* (100 Hz: 5 s) */
        if (missed)
            kprintf("rainyday: %u messages suppressed\n", missed);
        start = t ? t : 1, printed = missed = 0;
    }
    if (printed >= 10) {
        missed++;
        return 0;
    }
    printed++;
    return 1;
}

void kprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}

int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    struct sink s = { buf, n, 0 };
    format(&s, fmt, ap);
    if (n)
        buf[s.len < n ? s.len : n - 1] = 0;
    return (int)s.len;
}

int ksnprintf(char *buf, size_t n, const char *fmt, ...)
{
    struct sink s = { buf, n, 0 };
    va_list ap;
    va_start(ap, fmt);
    format(&s, fmt, ap);
    va_end(ap);
    if (n)
        buf[s.len < n ? s.len : n - 1] = 0;
    return (int)s.len;
}

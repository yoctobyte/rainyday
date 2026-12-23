/* Rainyday: printf for the kernel, to the console or into a buffer. What
   goes to the console is also kept in the kernel log (dmesg). */
#include "pstore.h"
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

static uint64_t log_dropped;            /* whole lines overwritten (/dev/kmsg's numbering) */
static int log_tail_bol = 1;            /* the oldest byte kept starts a line */

static void log_byte(char c)
{
    if (log_head >= LOG_SIZE) {         /* (the byte overwritten: the oldest) */
        char old = log_buf[log_head % LOG_SIZE];
        log_dropped += old == '\n';
        log_tail_bol = old == '\n';
    }
    log_buf[log_head % LOG_SIZE] = c;
    log_head++;
    if (log_head - log_tail > LOG_SIZE)
        log_tail = log_head - LOG_SIZE;
    if (log_read < log_tail)
        log_read = log_tail;
}

static int log_prio = 6;                /* the next line's (a /dev/kmsg write's own) */

static void log_putc(char c)
{
    if (!log_midline) {
        char stamp[40];
        uint64_t t = ticks;             /* 100 Hz */
        int n = ksnprintf(stamp, sizeof stamp, "<%d>[%5llu.%06llu] ", log_prio, t / 100, (t % 100) * 10000);
        for (int i = 0; i < n; i++) {
            log_byte(stamp[i]);
            pstore_putc(stamp[i]);
        }
        log_midline = 1;
    }
    log_byte(c);
    pstore_putc(c);
    if (c == '\n') {
        log_midline = 0;
        logtty_kick();                  /* (a USB serial console, ticket 0147) */
    }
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

/* the log's bytes from *pos on, as written ("<p>" and all), up to n; a
   *pos the ring has passed moves to its oldest byte, the bytes skipped
   added to *lost */
size_t klog_raw(uint64_t *pos, char *dst, size_t n, uint64_t *lost)
{
    uint64_t p = *pos;
    if (p < log_tail) {
        *lost += log_tail - p;
        p = log_tail;
    }
    size_t k = 0;
    while (p < log_head && k < n)
        dst[k++] = log_buf[p++ % LOG_SIZE];
    *pos = p;
    return k;
}

size_t klog_unread(void)
{
    return (size_t)(log_head - log_read);
}

void klog_clear(void)
{
    for (uint64_t p = log_tail; p < log_head; p++)    /* (cleared: /dev/kmsg's numbering goes on) */
        log_dropped += log_buf[p % LOG_SIZE] == '\n';
    log_tail = log_read = log_head;
    log_tail_bol = !log_midline;
}

/* ---- /dev/kmsg: records ---- */

static char at(uint64_t p)
{
    return log_buf[p % LOG_SIZE];
}

static uint64_t lines_between(uint64_t a, uint64_t b)  /* newlines in [a, b) */
{
    uint64_t k = 0;
    for (; a < b; a++)
        k += at(a) == '\n';
    return k;
}

void klog_first(uint64_t *pos, uint64_t *seq)
{
    uint64_t p = log_tail;
    uint64_t s = log_dropped;
    if (!log_tail_bol) {                /* (a line cut at the start: skipped) */
        while (p < log_head && at(p) != '\n')
            p++;
        if (p < log_head) {
            p++;
            s++;
        }
    }
    *pos = p;
    *seq = s;
}

void klog_end(uint64_t *pos, uint64_t *seq)
{
    uint64_t p, s;
    klog_first(&p, &s);
    uint64_t e = log_head;
    while (e > p && at(e - 1) != '\n')    /* (a line still being written: not yet) */
        e--;
    *pos = e;
    *seq = s + lines_between(p, e);
}

static int put_out(char *out, size_t n, size_t *k, char c)
{
    if (*k >= n)
        return -1;
    out[(*k)++] = c;
    return 0;
}

long klog_record(uint64_t *pos, uint64_t *seq, char *out, size_t n)
{
    if (*pos < log_tail) {
        klog_first(pos, seq);
        return -32;                     /* EPIPE: records were lost, told once */
    }
    uint64_t p = *pos, e = p;
    while (e < log_head && at(e) != '\n')
        e++;
    if (e >= log_head)
        return 0;                       /* none whole yet */
    /* "<prio>[secs.usecs] text" (each line kprintf keeps) */
    unsigned prio = 6;
    uint64_t secs = 0, usecs = 0;
    uint64_t q = p;
    if (at(q) == '<') {
        prio = 0;
        for (q++; q < e && at(q) >= '0' && at(q) <= '9'; q++)
            prio = prio * 10 + (unsigned)(at(q) - '0');
        if (q < e && at(q) == '>')
            q++;
    }
    if (q < e && at(q) == '[') {
        for (q++; q < e && at(q) == ' '; q++)
            ;
        for (; q < e && at(q) >= '0' && at(q) <= '9'; q++)
            secs = secs * 10 + (uint64_t)(at(q) - '0');
        if (q < e && at(q) == '.')
            for (q++; q < e && at(q) >= '0' && at(q) <= '9'; q++)
                usecs = usecs * 10 + (uint64_t)(at(q) - '0');
        if (q < e && at(q) == ']')
            q++;
        if (q < e && at(q) == ' ')
            q++;
    }
    char head[64];
    int hn = ksnprintf(head, sizeof head, "%u,%llu,%llu,-;", prio, (unsigned long long)*seq,
                       (unsigned long long)(secs * 1000000 + usecs));
    size_t k = 0;
    for (int i = 0; i < hn; i++)
        if (put_out(out, n, &k, head[i]) < 0)
            return -22;
    for (; q < e; q++) {
        unsigned char c = (unsigned char)at(q);
        if (c < ' ' || c == 127 || c == '\\') {      /* (as Linux: \xNN) */
            char x[5];
            ksnprintf(x, sizeof x, "\\x%02x", c);
            for (int i = 0; i < 4; i++)
                if (put_out(out, n, &k, x[i]) < 0)
                    return -22;
        } else if (put_out(out, n, &k, (char)c) < 0) {
            return -22;                 /* EINVAL: the record does not fit */
        }
    }
    if (put_out(out, n, &k, '\n') < 0)
        return -22;
    *pos = e + 1;
    (*seq)++;
    return (long)k;
}

/* a write to /dev/kmsg: "<N>" first sets the priority (a facility of 0
   made LOG_USER, as Linux), else LOG_USER|LOG_WARNING; kept in the log,
   not shown on the console */
void klog_inject(const char *s, size_t n)
{
    unsigned prio = 8 | 4;
    size_t i = 0;
    if (n > 2 && s[0] == '<') {
        unsigned v = 0;
        size_t j = 1;
        while (j < n && s[j] >= '0' && s[j] <= '9' && v < 10000)
            v = v * 10 + (unsigned)(s[j++] - '0');
        if (j > 1 && j < n && s[j] == '>') {
            prio = (v >> 3) ? v : (8 | (v & 7));
            i = j + 1;
        }
    }
    if (log_midline)
        log_putc('\n');                /* (a kernel line half written: ended first) */
    log_prio = (int)prio;
    int any = 0;
    for (; i < n; i++) {
        if (s[i] == '\n') {
            if (i + 1 == n)
                break;                  /* (a newline at the end: the record's own) */
        }
        log_putc(s[i]);
        any = 1;
    }
    if (any || !log_midline)
        log_putc('\n');
    log_prio = 6;
}

int klog_grew(void)
{
    static uint64_t seen;
    if (seen == log_head)
        return 0;
    seen = log_head;
    return 1;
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
        case 'o':
            put_unsigned(s, longs >= 2 ? va_arg(ap, uint64_t) : longs ? va_arg(ap, unsigned long) : va_arg(ap, unsigned),
                         8, width, pad, 0, left);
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

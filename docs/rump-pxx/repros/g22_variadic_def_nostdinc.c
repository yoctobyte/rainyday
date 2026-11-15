/* compile with -nostdinc --system-libs (the kernel's flags + the only switch that
 * stops header synthesis): defining a variadic function needs __pxx_va_start_impl,
 * declared only by pxx's crtl <stdarg.h>; with NetBSD's stdarg (__builtin_va_*)
 * the error is "invalid symbol in lea" */
typedef __builtin_va_list va_list;
int vf(const char *, va_list);
int setm(const char *fmt, ...) { va_list ap; __builtin_va_start(ap, fmt); int n = vf(fmt, ap); __builtin_va_end(ap); return n; }

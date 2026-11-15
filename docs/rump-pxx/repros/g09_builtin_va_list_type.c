/* sys/ansi.h / machine/ansi.h: typedef __builtin_va_list __va_list; */
typedef __builtin_va_list __va_list;
typedef __va_list va_list;
int f(int n, ...) { va_list ap; __builtin_va_start(ap, n); int r = __builtin_va_arg(ap, int); __builtin_va_end(ap); return r; }

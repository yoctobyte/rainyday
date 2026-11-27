/* Trial-only shims: each line papers over ONE pxx gap so the next gap shows.
 * None of these is a fix; see REPORT.md. */
/* G: _Pragma operator unsupported at file scope */
#define _Pragma(x)
/* G: __typeof_unqual__ (gcc 14+, used by sys/atomic.h when __GNUC__ >= 14) */
#define __typeof_unqual__ __typeof__
/* G: __builtin_va_list is not a type (typedef __builtin_va_list __va_list fails) */
/* and __builtin_va_start/arg need pxx-internal helpers declared only in crtl <stdarg.h> */
#include <stdarg.h>      /* pxx's own (its lib/crtl/include, first on the include path) */
#undef va_start
#undef va_arg
#undef va_end
#undef va_copy
#define __builtin_va_list va_list
/* G: __builtin_memcpy & co. need a prior declaration of memcpy & co. */
void *memcpy(void *, const void *, unsigned long);
void *memset(void *, int, unsigned long);
void *memmove(void *, const void *, unsigned long);
int memcmp(const void *, const void *, unsigned long);
unsigned long strlen(const char *);
/* G: missing builtins (each errors "call to undeclared function") */
#define __builtin_return_address(n) ((void *)0)
#define __builtin_frame_address(n) ((void *)0)
#define __builtin_prefetch(...) ((void)0)
#define __builtin_unreachable() ((void)0)

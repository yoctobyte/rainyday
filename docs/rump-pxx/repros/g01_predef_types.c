/* gcc predefines these; NetBSD's sys/common_ansi.h #errors without them */
#ifndef __PTRDIFF_TYPE__
#error __PTRDIFF_TYPE__ not present
#endif
#ifndef __SIZE_TYPE__
#error __SIZE_TYPE__ not present
#endif
#ifndef __WCHAR_TYPE__
#error __WCHAR_TYPE__ not present
#endif
#ifndef __WINT_TYPE__
#error __WINT_TYPE__ not present
#endif
#ifndef __INT64_TYPE__
#error __INT64_TYPE__ not present
#endif
#ifndef __ELF__
#error __ELF__ not present (NetBSD cdefs.h then picks cdefs_aout.h)
#endif
__SIZE_TYPE__ n;

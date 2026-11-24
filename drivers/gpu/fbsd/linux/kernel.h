/* drivers/gpu/fbsd: LinuxKPI's, with Linux's __is_constexpr (an integer
   constant expression for gcc too: LinuxKPI's __builtin_constant_p is one
   only for clang, which drm-kmod builds with; i915's REG_BIT puts it in a
   bit-field's width) */
#include_next <linux/kernel.h>
#ifndef RAINYDAY_IS_CONSTEXPR
#define RAINYDAY_IS_CONSTEXPR
#undef __is_constexpr
#define __is_constexpr(x) (sizeof(int) == sizeof(*(8 ? ((void *)((long)(x) * 0l)) : (int *)8)))
#endif

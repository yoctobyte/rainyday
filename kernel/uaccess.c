/* Rainyday: user memory, checked for range, then the arch's raw copies
   (uaccess.h; ticket 0024). */
#include "uaccess.h"
#include "errno.h"
#include "asm/layout.h"

int uaccess_strict, selftest_probe, uaccess_probing;
int vdso_off, vdso_slow;                           /* (vdso.h: here, with or without CONFIG_VDSO) */

/* all of [va, va + n) in the user half */
static int user_range(uint64_t va, uint64_t n)
{
    return va < USER_TOP && n <= USER_TOP - va;
}

long copy_from_user(void *dst, uint64_t src, uint64_t n)
{
    if (!n)
        return 0;
    if (!user_range(src, n))
        return -EFAULT;
    return copy_from_user_raw(dst, (const void *)(unsigned long)src, n);
}

long copy_to_user(uint64_t dst, const void *src, uint64_t n)
{
    if (!n)
        return 0;
    if (!user_range(dst, n))
        return -EFAULT;
    return copy_to_user_raw((void *)(unsigned long)dst, src, n);
}

long strncpy_from_user(char *dst, uint64_t src, uint64_t max)
{
    if (!max)
        return -ENAMETOOLONG;
    if (src >= USER_TOP)
        return -EFAULT;
    uint64_t lim = USER_TOP - src < max ? USER_TOP - src : max;
    long r = strncpy_from_user_raw(dst, (const char *)(unsigned long)src, lim);
    if (r < 0)
        return r;
    if ((uint64_t)r == lim)             /* no NUL: past the user half, or too long */
        return lim < max ? -EFAULT : -ENAMETOOLONG;
    return r;
}

long get_user_u32(uint32_t *dst, uint64_t va)
{
    if ((va & 3) || !user_range(va, 4))
        return -EFAULT;
    return get_user_u32_raw(dst, (const uint32_t *)(unsigned long)va);
}

long cmpxchg_user_u32(uint64_t va, uint32_t old, uint32_t nv, uint32_t *seen)
{
    if ((va & 3) || !user_range(va, 4))
        return -EFAULT;
    return cmpxchg_user_u32_raw((uint32_t *)(unsigned long)va, old, nv, seen);
}

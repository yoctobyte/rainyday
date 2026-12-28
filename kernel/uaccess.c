/* Rainyday: user memory, checked for range, then the arch's raw copies
   (uaccess.h; ticket 0024). */
#include "uaccess.h"
#include "errno.h"
#include "nospec.h"
#include "asm/layout.h"

int uaccess_strict, selftest_probe, uaccess_probing;
int vdso_off, vdso_slow;                           /* (vdso.h: here, with or without CONFIG_VDSO) */

/* all of [va, va + n) in the user half */
static int user_range(uint64_t va, uint64_t n)
{
    return va < USER_TOP && n <= USER_TOP - va;
}

/* va, or 0 where va >= USER_TOP, without a branch: after user_range's
   check, so a mispredicted check cannot steer a copy at the kernel's half
   (0163: Spectre v1; Linux's mask_user_address). 0 is never mapped: the
   speculated access only faults. */
static uint64_t user_mask(uint64_t va)
{
    /* (va hidden first: after the check the compiler knows it is below
       USER_TOP, works the mask out to be all ones and drops it) */
    __asm__ volatile ("" : "+r"(va));
    uint64_t m = (uint64_t)(~(int64_t)(va | (USER_TOP - 1 - va)) >> 63);
    nospec_value(m);
    return va & m;
}

long copy_from_user(void *dst, uint64_t src, uint64_t n)
{
    if (!n)
        return 0;
    if (!user_range(src, n))
        return -EFAULT;
    return copy_from_user_raw(dst, (const void *)(unsigned long)user_mask(src), n);
}

long copy_to_user(uint64_t dst, const void *src, uint64_t n)
{
    if (!n)
        return 0;
    if (!user_range(dst, n))
        return -EFAULT;
    return copy_to_user_raw((void *)(unsigned long)user_mask(dst), src, n);
}

long seg_copy(const struct seg *v, long cnt, uint64_t at, char *k, uint64_t n, int out)
{
    for (long i = 0; i < cnt && n; i++) {
        if (at >= v[i].len) {
            at -= v[i].len;
            continue;
        }
        uint64_t m = v[i].len - at < n ? v[i].len - at : n;
        if (out ? copy_to_user(v[i].base + at, k, m) : copy_from_user(k, v[i].base + at, m))
            return -EFAULT;
        k += m;
        n -= m;
        at = 0;
    }
    return 0;
}

long strncpy_from_user(char *dst, uint64_t src, uint64_t max)
{
    if (!max)
        return -ENAMETOOLONG;
    if (src >= USER_TOP)
        return -EFAULT;
    uint64_t lim = USER_TOP - src < max ? USER_TOP - src : max;
    long r = strncpy_from_user_raw(dst, (const char *)(unsigned long)user_mask(src), lim);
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
    return get_user_u32_raw(dst, (const uint32_t *)(unsigned long)user_mask(va));
}

long cmpxchg_user_u32(uint64_t va, uint32_t old, uint32_t nv, uint32_t *seen)
{
    if ((va & 3) || !user_range(va, 4))
        return -EFAULT;
    return cmpxchg_user_u32_raw((uint32_t *)(unsigned long)user_mask(va), old, nv, seen);
}

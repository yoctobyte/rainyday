/* Rainyday Xtensa: user memory without an MMU (uaccess.h). Nothing faults
   in on demand here: the regions are checked, then the bytes copied. */
#include "../../uaccess.h"
#include "../../proc.h"
#include "../../errno.h"
#include "../../lib/string.h"
#include "asm/atomic.h"

long copy_from_user_raw(void *dst, const void *src, uint64_t n)
{
    if (!uvm_range_ok(current, (uint64_t)(unsigned long)src, n))
        return -EFAULT;
    memcpy(dst, src, n);
    return 0;
}

long copy_to_user_raw(void *dst, const void *src, uint64_t n)
{
    if (!uvm_range_ok(current, (uint64_t)(unsigned long)dst, n))
        return -EFAULT;
    memcpy(dst, src, n);
    return 0;
}

long strncpy_from_user_raw(char *dst, const char *src, uint64_t max)
{
    uint64_t va = (uint64_t)(unsigned long)src;
    for (uint64_t i = 0; i < max; i++) {
        if (i == 0 || ((va + i) & 4095) == 0)
            if (!uvm_range_ok(current, va + i, 1))
                return -EFAULT;
        char c = src[i];
        dst[i] = c;
        if (c == 0)
            return (long)i;
    }
    return (long)max;
}

long get_user_u32_raw(uint32_t *dst, const uint32_t *src)
{
    if (!uvm_range_ok(current, (uint64_t)(unsigned long)src, 4))
        return -EFAULT;
    *dst = *(const volatile uint32_t *)src;
    return 0;
}

long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv, uint32_t *seen)
{
    if (!uvm_range_ok(current, (uint64_t)(unsigned long)uaddr, 4))
        return -EFAULT;
    *seen = cmpxchg32((volatile uint32_t *)uaddr, old, nv);
    return 0;
}

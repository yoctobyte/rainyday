/* Rainyday: the kernel's reads and writes of user memory (ticket 0024).
   A bad user pointer (not mapped, or not for this access) is -EFAULT here,
   never a kill: the arch's raw functions recover from their own faults
   (x86-64: arch/x86_64/uaccess.S). A syscall copies its arguments in once,
   works on the copy, and copies its results out: another thread can then
   neither change them under it nor unmap them, and no kernel pointer is
   kept across a user access that may sleep (ticket 0023). */
#ifndef RAINYDAY_UACCESS_H
#define RAINYDAY_UACCESS_H

#include <stdint.h>

long copy_from_user(void *dst, uint64_t src, uint64_t n);          /* 0, or -EFAULT */
long copy_to_user(uint64_t dst, const void *src, uint64_t n);      /* 0, or -EFAULT */
/* a string of at most max bytes with its NUL, into dst: its length, or
   -ENAMETOOLONG (no NUL within max), or -EFAULT */
long strncpy_from_user(char *dst, uint64_t src, uint64_t max);

/* one value: get_user(x, va), put_user(x, va) (0, or -EFAULT) */
#define get_user(x, va) copy_from_user(&(x), (uint64_t)(va), sizeof(x))
#define put_user(x, va) copy_to_user((uint64_t)(va), &(x), sizeof(x))

/* a 32-bit user word (aligned): read in one load, or compared and
   exchanged atomically (*seen: what it held); 0, or -EFAULT */
long get_user_u32(uint32_t *dst, uint64_t va);
long cmpxchg_user_u32(uint64_t va, uint32_t old, uint32_t nv, uint32_t *seen);

/* the arch's: no range check, a fault is -EFAULT */
long copy_from_user_raw(void *dst, const void *src, uint64_t n);
long copy_to_user_raw(void *dst, const void *src, uint64_t n);
long strncpy_from_user_raw(char *dst, const char *src, uint64_t max);  /* length, max (no NUL), -EFAULT */
long get_user_u32_raw(uint32_t *dst, const uint32_t *src);
long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv, uint32_t *seen);

#endif

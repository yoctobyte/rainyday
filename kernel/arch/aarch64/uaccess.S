/* Rainyday aarch64: the kernel's reads and writes of user memory (ticket
 * 0024), as on x86-64: a fault in [uaccess_start, uaccess_fault) that
 * uvm_fault cannot satisfy resumes at uaccess_fault (trap(), cpu.c), which
 * returns -EFAULT from the function that faulted: so these keep nothing on
 * the stack. The range is the table.
 * LDTR and STTR access memory as the program could (EL0's rights), so PAN
 * stays on and a page the program may not touch is refused here too. The
 * exclusives have no such form: PAN goes off around them (cpu_has_pan). */
        .text
        .globl uaccess_start, uaccess_fault
        .globl copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
        .globl get_user_u32_raw, cmpxchg_user_u32_raw

#define PAN_OFF .inst 0xd500409f        /* msr pan, #0 (ARMv8.1) */
#define PAN_ON  .inst 0xd500419f        /* msr pan, #1 */

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n): 0, or -EFAULT */
copy_from_user_raw:
        cmp     x2, #32
        b.lo    2f
1:      ldtr    x3, [x1]
        ldtr    x4, [x1, #8]
        ldtr    x5, [x1, #16]
        ldtr    x6, [x1, #24]
        stp     x3, x4, [x0]
        stp     x5, x6, [x0, #16]
        add     x1, x1, #32
        add     x0, x0, #32
        sub     x2, x2, #32
        cmp     x2, #32
        b.hs    1b
2:      cmp     x2, #8
        b.lo    3f
        ldtr    x3, [x1]
        str     x3, [x0], #8
        add     x1, x1, #8
        sub     x2, x2, #8
        b       2b
3:      cbz     x2, 4f
        ldtrb   w3, [x1]
        strb    w3, [x0], #1
        add     x1, x1, #1
        sub     x2, x2, #1
        b       3b
4:      mov     x0, xzr
        ret

/* long copy_to_user_raw(void *dst, const void *src, uint64_t n) */
copy_to_user_raw:
        cmp     x2, #32
        b.lo    2f
1:      ldp     x3, x4, [x1]
        ldp     x5, x6, [x1, #16]
        sttr    x3, [x0]
        sttr    x4, [x0, #8]
        sttr    x5, [x0, #16]
        sttr    x6, [x0, #24]
        add     x1, x1, #32
        add     x0, x0, #32
        sub     x2, x2, #32
        cmp     x2, #32
        b.hs    1b
2:      cmp     x2, #8
        b.lo    3f
        ldr     x3, [x1], #8
        sttr    x3, [x0]
        add     x0, x0, #8
        sub     x2, x2, #8
        b       2b
3:      cbz     x2, 4f
        ldrb    w3, [x1], #1
        sttrb   w3, [x0]
        add     x0, x0, #1
        sub     x2, x2, #1
        b       3b
4:      mov     x0, xzr
        ret

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        mov     x4, xzr
1:      cmp     x4, x2
        b.hs    2f
        ldtrb   w3, [x1]
        strb    w3, [x0, x4]
        cbz     w3, 2f
        add     x1, x1, #1
        add     x4, x4, #1
        b       1b
2:      mov     x0, x4
        ret

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one load */
get_user_u32_raw:
        ldtr    w2, [x1]
        str     w2, [x0]
        mov     x0, xzr
        ret

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically (a full barrier);
   *seen = what it held; 0 or -EFAULT */
cmpxchg_user_u32_raw:
        adrp    x7, cpu_has_pan
        ldr     w7, [x7, #:lo12:cpu_has_pan]
        cbz     w7, 1f
        PAN_OFF
1:      ldxr    w4, [x0]
        cmp     w4, w1
        b.ne    2f
        stlxr   w5, w2, [x0]
        cbnz    w5, 1b
2:      dmb     ish
        cbz     w7, 3f
        PAN_ON
3:      str     w4, [x3]
        mov     x0, xzr
        ret

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        adrp    x7, cpu_has_pan
        ldr     w7, [x7, #:lo12:cpu_has_pan]
        cbz     w7, 1f
        PAN_ON
1:      mov     x0, #-14
        ret

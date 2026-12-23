/* Rainyday arm: the kernel's reads and writes of user memory (ticket 0024),
 * as aarch64's: a fault in [uaccess_start, uaccess_fault) that uvm_fault
 * cannot satisfy resumes at uaccess_fault (trap(), cpu.c), which returns
 * -EFAULT from the function that faulted: so these keep nothing on the
 * stack. LDRT and STRT access memory as the program could, so a page the
 * program may not touch is refused here too. The lengths are 64 bits (an
 * even register and the next); no more than 32 of them count. */
#include "asm/insn.h"
        .syntax unified
        .arm
        .text
        .globl  uaccess_start, uaccess_fault
        .globl  copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
        .globl  get_user_u32_raw, cmpxchg_user_u32_raw

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n): 0, or -EFAULT */
copy_from_user_raw:
        USER_MEMORY_OPEN r12
        subs    r2, r2, #16
        blo     2f
1:      ldrt    r3, [r1], #4
        ldrt    r12, [r1], #4
        str     r3, [r0], #4
        str     r12, [r0], #4
        ldrt    r3, [r1], #4
        ldrt    r12, [r1], #4
        str     r3, [r0], #4
        str     r12, [r0], #4
        subs    r2, r2, #16
        bhs     1b
2:      add     r2, r2, #16
3:      subs    r2, r2, #4
        blo     4f
        ldrt    r3, [r1], #4
        str     r3, [r0], #4
        b       3b
4:      adds    r2, r2, #4
        beq     6f
5:      ldrbt   r3, [r1], #1
        strb    r3, [r0], #1
        subs    r2, r2, #1
        bne     5b
6:      USER_MEMORY_CLOSE
        mov     r0, #0
        bx      lr

/* long copy_to_user_raw(void *dst, const void *src, uint64_t n) */
copy_to_user_raw:
        USER_MEMORY_OPEN r12
        subs    r2, r2, #16
        blo     2f
1:      ldr     r3, [r1], #4
        ldr     r12, [r1], #4
        strt    r3, [r0], #4
        strt    r12, [r0], #4
        ldr     r3, [r1], #4
        ldr     r12, [r1], #4
        strt    r3, [r0], #4
        strt    r12, [r0], #4
        subs    r2, r2, #16
        bhs     1b
2:      add     r2, r2, #16
3:      subs    r2, r2, #4
        blo     4f
        ldr     r3, [r1], #4
        strt    r3, [r0], #4
        b       3b
4:      adds    r2, r2, #4
        beq     6f
5:      ldrb    r3, [r1], #1
        strbt   r3, [r0], #1
        subs    r2, r2, #1
        bne     5b
6:      USER_MEMORY_CLOSE
        mov     r0, #0
        bx      lr

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        USER_MEMORY_OPEN r12
        mov     r12, #0
1:      cmp     r12, r2
        bhs     2f
        ldrbt   r3, [r1], #1
        strb    r3, [r0, r12]
        cmp     r3, #0
        beq     2f
        add     r12, r12, #1
        b       1b
2:      USER_MEMORY_CLOSE
        mov     r0, r12
        bx      lr

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one load */
get_user_u32_raw:
        USER_MEMORY_OPEN r2
        ldrt    r2, [r1]
        str     r2, [r0]
        USER_MEMORY_CLOSE
        mov     r0, #0
        bx      lr

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically (a full barrier);
   *seen = what it held; 0 or -EFAULT. (The exclusives have no form with a
   program's rights; the caller checked the range, and a page read-only to
   the program is so to the kernel.) The stack is not used: what is kept
   while it runs is in the caller's registers. */
cmpxchg_user_u32_raw:
        USER_MEMORY_OPEN r12
        DMB_ISH
1:      ldrex   r12, [r0]
        cmp     r12, r1
        bne     2f
        strex   r12, r2, [r0]
        cmp     r12, #0
        bne     1b
        mov     r12, r1                 /* (it held old) */
2:      DMB_ISH
        str     r12, [r3]
        USER_MEMORY_CLOSE
        mov     r0, #0
        bx      lr

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        USER_MEMORY_CLOSE
        mvn     r0, #13
        bx      lr

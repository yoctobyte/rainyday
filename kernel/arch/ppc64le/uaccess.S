/* Rainyday ppc64le: the kernel's reads and writes of user memory (ticket
 * 0024), as on x86-64: a fault in [uaccess_start, uaccess_fault) that
 * uvm_fault cannot satisfy resumes at uaccess_fault (trap(), cpu.c), which
 * returns -EFAULT from the function that faulted: so these keep nothing on
 * the stack. The range is the table. The AMR lets the kernel at a program's
 * pages only here. */
#include "ppc64.h"
        .text
        .globl uaccess_start, uaccess_fault
        .globl copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
        .globl get_user_u32_raw, cmpxchg_user_u32_raw
.macro  OPEN
        li      %r12, 0
        isync
        mtspr   SPR_AMR, %r12
        isync
.endm
.macro  CLOSE
        lis     %r12, AMR_BLOCKED - 0x10000
        sldi    %r12, %r12, 32
        isync
        mtspr   SPR_AMR, %r12
        isync
        ld      %r12, CPU_FLUSH_COPY(%r13)      /* (the L1 cache: no program's data for a later speculation: CVE-2020-4788) */
        cmpldi  %r12, 1
        blt     9f
        beq     8f
        mtspr   SPR_TRIG2, %r12
        b       9f
8:      ori     %r31, %r31, 0
        ori     %r30, %r30, 0
9:
.endm

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n): 0, or
   -EFAULT; copy_to_user_raw the same */
copy_from_user_raw:
copy_to_user_raw:
        OPEN
        srdi.   %r0, %r5, 5
        beq     2f
        mtctr   %r0
1:      ld      %r8, 0(%r4)
        ld      %r9, 8(%r4)
        ld      %r10, 16(%r4)
        ld      %r11, 24(%r4)
        std     %r8, 0(%r3)
        std     %r9, 8(%r3)
        std     %r10, 16(%r3)
        std     %r11, 24(%r3)
        addi    %r4, %r4, 32
        addi    %r3, %r3, 32
        bdnz    1b
        andi.   %r5, %r5, 31
2:      cmpldi  %r5, 8
        blt     3f
        ld      %r8, 0(%r4)
        std     %r8, 0(%r3)
        addi    %r4, %r4, 8
        addi    %r3, %r3, 8
        addi    %r5, %r5, -8
        b       2b
3:      cmpldi  %r5, 0
        beq     5f
        mtctr   %r5
4:      lbz     %r8, 0(%r4)
        stb     %r8, 0(%r3)
        addi    %r4, %r4, 1
        addi    %r3, %r3, 1
        bdnz    4b
5:      CLOSE
        li      %r3, 0
        blr

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        OPEN
        li      %r9, 0
1:      cmpld   %r9, %r5
        bge     2f
        lbzx    %r8, %r4, %r9
        stbx    %r8, %r3, %r9
        cmpdi   %r8, 0
        beq     2f
        addi    %r9, %r9, 1
        b       1b
2:      CLOSE
        mr      %r3, %r9
        blr

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one load */
get_user_u32_raw:
        OPEN
        lwz     %r8, 0(%r4)
        stw     %r8, 0(%r3)
        CLOSE
        li      %r3, 0
        blr

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically (a full barrier);
   *seen = what it held; 0 or -EFAULT */
cmpxchg_user_u32_raw:
        OPEN
        sync
1:      lwarx   %r8, 0, %r3
        cmpw    %r8, %r4
        bne     2f
        stwcx.  %r5, 0, %r3
        bne     1b
2:      sync
        stw     %r8, 0(%r6)
        CLOSE
        li      %r3, 0
        blr

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        CLOSE
        li      %r3, -14
        blr

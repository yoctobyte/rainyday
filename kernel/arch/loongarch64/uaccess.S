/* Rainyday loongarch64: the kernel's reads and writes of user memory (ticket
 * 0024), as on x86-64: a fault in [uaccess_start, uaccess_fault) that
 * uvm_fault cannot satisfy resumes at uaccess_fault (trap(), cpu.c), which
 * returns -EFAULT from the function that faulted: so these keep nothing on
 * the stack. The range is the table. (The architecture has no SMAP: a stray
 * access elsewhere shows only when it faults.) */
        .text
        .globl uaccess_start, uaccess_fault
        .globl copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
        .globl get_user_u32_raw, cmpxchg_user_u32_raw

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n): 0, or
   -EFAULT; copy_to_user_raw the same. Words where both are aligned alike */
copy_from_user_raw:
copy_to_user_raw:
        xor     $t0, $a0, $a1
        andi    $t0, $t0, 7
        bnez    $t0, 4f
1:      andi    $t0, $a0, 7             /* to a word's start */
        beqz    $t0, 2f
        beqz    $a2, 5f
        ld.bu   $t1, $a1, 0
        st.b    $t1, $a0, 0
        addi.d  $a1, $a1, 1
        addi.d  $a0, $a0, 1
        addi.d  $a2, $a2, -1
        b       1b
2:      li.w    $t0, 32
        bltu    $a2, $t0, 3f
        ld.d    $t1, $a1, 0
        ld.d    $t2, $a1, 8
        ld.d    $t3, $a1, 16
        ld.d    $t4, $a1, 24
        st.d    $t1, $a0, 0
        st.d    $t2, $a0, 8
        st.d    $t3, $a0, 16
        st.d    $t4, $a0, 24
        addi.d  $a1, $a1, 32
        addi.d  $a0, $a0, 32
        addi.d  $a2, $a2, -32
        b       2b
3:      li.w    $t0, 8
        bltu    $a2, $t0, 4f
        ld.d    $t1, $a1, 0
        st.d    $t1, $a0, 0
        addi.d  $a1, $a1, 8
        addi.d  $a0, $a0, 8
        addi.d  $a2, $a2, -8
        b       3b
4:      beqz    $a2, 5f
        ld.bu   $t1, $a1, 0
        st.b    $t1, $a0, 0
        addi.d  $a1, $a1, 1
        addi.d  $a0, $a0, 1
        addi.d  $a2, $a2, -1
        b       4b
5:      move    $a0, $zero
        ret

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        move    $t0, $zero
1:      bgeu    $t0, $a2, 2f
        ld.bu   $t1, $a1, 0
        stx.b   $t1, $a0, $t0
        beqz    $t1, 2f
        addi.d  $a1, $a1, 1
        addi.d  $t0, $t0, 1
        b       1b
2:      move    $a0, $t0
        ret

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one load */
get_user_u32_raw:
        ld.w    $t0, $a1, 0
        st.w    $t0, $a0, 0
        move    $a0, $zero
        ret

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically (a full barrier);
   *seen = what it held; 0 or -EFAULT */
cmpxchg_user_u32_raw:
        addi.w  $a1, $a1, 0
        dbar    0
1:      ll.w    $t0, $a0, 0
        bne     $t0, $a1, 2f
        move    $t1, $a2
        sc.w    $t1, $a0, 0
        beqz    $t1, 1b
2:      dbar    0
        st.w    $t0, $a3, 0
        move    $a0, $zero
        ret

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        li.w    $a0, -14
        ret

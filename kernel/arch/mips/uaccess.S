/* Rainyday mips: the kernel's reads and writes of user memory (ticket 0024),
 * as aarch64's: a fault in [uaccess_start, uaccess_fault) that uvm_fault
 * cannot satisfy resumes at uaccess_fault (trap(), cpu.c), which returns
 * -EFAULT from the function that faulted: so these keep nothing on the
 * stack. A page the program may not touch has no valid entry in the TLB for
 * the kernel either. The lengths are 64 bits (a2 and a3); no more than 32
 * of them count: a3. */
        .set    noreorder
        .text
        .globl  uaccess_start, uaccess_fault
        .globl  copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
        .globl  get_user_u32_raw, cmpxchg_user_u32_raw

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n): 0, or -EFAULT */
copy_from_user_raw:
copy_to_user_raw:
        or      $t0, $a0, $a1
        andi    $t0, $t0, 3
        bnez    $t0, 3f
         sltiu  $t0, $a3, 16
        bnez    $t0, 2f
         nop
1:      lw      $t0, 0($a1)
        lw      $t1, 4($a1)
        lw      $t2, 8($a1)
        lw      $t3, 12($a1)
        sw      $t0, 0($a0)
        sw      $t1, 4($a0)
        sw      $t2, 8($a0)
        sw      $t3, 12($a0)
        addiu   $a3, $a3, -16
        addiu   $a1, $a1, 16
        sltiu   $t0, $a3, 16
        beqz    $t0, 1b
         addiu  $a0, $a0, 16
2:      sltiu   $t0, $a3, 4
        bnez    $t0, 3f
         nop
        lw      $t0, 0($a1)
        sw      $t0, 0($a0)
        addiu   $a3, $a3, -4
        addiu   $a1, $a1, 4
        b       2b
         addiu  $a0, $a0, 4
3:      beqz    $a3, 5f
         nop
4:      lbu     $t0, 0($a1)
        sb      $t0, 0($a0)
        addiu   $a3, $a3, -1
        addiu   $a1, $a1, 1
        bnez    $a3, 4b
         addiu  $a0, $a0, 1
5:      jr      $ra
         move   $v0, $zero

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        move    $v0, $zero
1:      beq     $v0, $a3, 2f
         addu   $t1, $a1, $v0
        lbu     $t0, 0($t1)
        addu    $t2, $a0, $v0
        beqz    $t0, 2f
         sb     $t0, 0($t2)
        b       1b
         addiu  $v0, $v0, 1
2:      jr      $ra
         nop

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one load */
get_user_u32_raw:
        lw      $t0, 0($a1)
        sw      $t0, 0($a0)
        jr      $ra
         move   $v0, $zero

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically (a full barrier);
   *seen = what it held; 0 or -EFAULT */
cmpxchg_user_u32_raw:
        sync
1:      ll      $t0, 0($a0)
        bne     $t0, $a1, 2f
         move   $t1, $a2
        sc      $t1, 0($a0)
        beqz    $t1, 1b
         nop
2:      sync
        sw      $t0, 0($a3)
        jr      $ra
         move   $v0, $zero

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        jr      $ra
         li     $v0, -14

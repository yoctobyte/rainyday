/*
 * Rainyday mips: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
        .set    noreorder
        .set    noat
        .text
        .globl  suspend_save, suspend_jump
suspend_save:
        .irp    n, 16,17,18,19,20,21,22,23
        sw      $\n, ((\n - 16) * 4)($a0)
        .endr
        sw      $fp, 32($a0)
        sw      $sp, 36($a0)
        sw      $ra, 40($a0)
        jr      $ra
         move   $v0, $zero

suspend_jump:
        .irp    n, 16,17,18,19,20,21,22,23
        lw      $\n, ((\n - 16) * 4)($a0)
        .endr
        lw      $fp, 32($a0)
        lw      $sp, 36($a0)
        lw      $ra, 40($a0)
        jr      $ra
         addiu  $v0, $zero, 1

/*
 * The last step, copied to a page of its own: hib_stub(list, stack, where
 * to). Each page of the list copied to its place, all in KSEG0. Position
 * independent; no stack, and nothing of the kernel's, until the end. (A
 * node's numbers have 64 bits: here their low halves, the second words.)
 */
        .globl  hib_stub, hib_stub_end
hib_stub:
1:      beqz    $a0, 5f
         nop
        lw      $t0, 4($a0)             /* the next node; how many pairs */
        lw      $t1, 12($a0)
        addiu   $t2, $a0, 16
2:      beqz    $t1, 4f
         addiu  $t1, $t1, -1
        lw      $t3, 4($t2)             /* where to, where from */
        lw      $t4, 12($t2)
        addiu   $t2, $t2, 16
        addiu   $t5, $t3, 4096
3:      lw      $t6, 0($t4)
        lw      $t7, 4($t4)
        lw      $t8, 8($t4)
        lw      $t9, 12($t4)
        addiu   $t4, $t4, 16
        sw      $t6, 0($t3)
        sw      $t7, 4($t3)
        sw      $t8, 8($t3)
        sw      $t9, 12($t3)
        addiu   $t3, $t3, 16
        bne     $t3, $t5, 3b
         nop
        b       2b
         nop
4:      b       1b
         move   $a0, $t0
5:      sync
        addiu   $sp, $a1, -32
        move    $fp, $zero
        jr      $a2
         move   $ra, $zero
hib_stub_end:

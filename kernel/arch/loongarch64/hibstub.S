/*
 * Rainyday loongarch64: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
#include "asm/layout.h"
#include "loongarch.h"

        .text
        .globl  suspend_save, suspend_jump
suspend_save:
        st.d    $ra, $a0, 0
        st.d    $sp, $a0, 8
        st.d    $fp, $a0, 16
        st.d    $s0, $a0, 24
        st.d    $s1, $a0, 32
        st.d    $s2, $a0, 40
        st.d    $s3, $a0, 48
        st.d    $s4, $a0, 56
        st.d    $s5, $a0, 64
        st.d    $s6, $a0, 72
        st.d    $s7, $a0, 80
        st.d    $s8, $a0, 88
        move    $a0, $zero
        ret

suspend_jump:
        ld.d    $ra, $a0, 0
        ld.d    $sp, $a0, 8
        ld.d    $fp, $a0, 16
        ld.d    $s0, $a0, 24
        ld.d    $s1, $a0, 32
        ld.d    $s2, $a0, 40
        ld.d    $s3, $a0, 48
        ld.d    $s4, $a0, 56
        ld.d    $s5, $a0, 64
        ld.d    $s6, $a0, 72
        ld.d    $s7, $a0, 80
        ld.d    $s8, $a0, 88
        li.w    $a0, 1
        ret

/*
 * The last step: hib_stub(list, stack, where to). Each page of the list
 * copied to its place, through the window. It runs from the kernel's own code:
 * the image's is the same, at the same place (hib_sum_add), so what is
 * written over it is what is there. No stack and no data until the end.
 */
        .globl  hib_stub
hib_stub:
        beqz    $a0, 3f
        ld.d    $t0, $a0, 0             /* the next node; how many pairs */
        ld.d    $t1, $a0, 8
        addi.d  $t2, $a0, 16
1:      beqz    $t1, 2f
        ld.d    $t3, $t2, 0             /* where to, where from */
        ld.d    $t4, $t2, 8
        addi.d  $t2, $t2, 16
        li.w    $t5, 512
4:      ld.d    $t6, $t4, 0
        ld.d    $t7, $t4, 8
        st.d    $t6, $t3, 0
        st.d    $t7, $t3, 8
        addi.d  $t4, $t4, 16
        addi.d  $t3, $t3, 16
        addi.d  $t5, $t5, -2
        bnez    $t5, 4b
        addi.d  $t1, $t1, -1
        b       1b
2:      move    $a0, $t0
        b       hib_stub
3:      dbar    0
        ibar    0
        invtlb  0, $zero, $zero         /* (the tables are the image's now) */
        move    $sp, $a1
        move    $fp, $zero
        jr      $a2

/*
 * A core that is off, as far as one can be here: hib_wait(&flag) says so and
 * then waits for a message as in the firmware, its mailbox 0 the address to go
 * to (core_wake). The kernel's code too, and nothing of its data: an image may
 * be copied over it all.
 */
        .globl  hib_wait
hib_wait:
        li.w    $t0, IOCSR_MBUF0
        iocsrwr.d $zero, $t0
        dbar    0
        li.w    $t1, 1
        st.w    $t1, $a0, 0
        dbar    0
        li.d    $t2, DIRECT_MAP
1:      iocsrrd.d $t1, $t0
        beqz    $t1, 1b
        dbar    0
        ibar    0
        or      $t1, $t1, $t2
        jr      $t1

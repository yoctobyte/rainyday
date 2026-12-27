/*
 * Rainyday ppc64le: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 * (r2 and r13 are the kernel's and the CPU's, always.)
 */
#include "asm/layout.h"
#include "asm/trap.h"
#include "ppc64.h"

        .text
        .globl suspend_save, suspend_jump
suspend_save:
        mflr    %r0
        std     %r0, 0(%r3)
        std     %r1, 8(%r3)
        mfcr    %r0
        std     %r0, 16(%r3)
        .irp    n, 14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        std     %r\n, 24 + (\n - 14) * 8(%r3)
        .endr
        li      %r3, 0
        blr

suspend_jump:
        ld      %r0, 0(%r3)
        mtlr    %r0
        ld      %r1, 8(%r3)
        ld      %r0, 16(%r3)
        mtcr    %r0
        .irp    n, 14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        ld      %r\n, 24 + (\n - 14) * 8(%r3)
        .endr
        li      %r3, 1
        blr

/* on with translation off at the next instruction, little-endian; uses r0, r11 and LR */
.macro  REAL_MODE
        bcl     20, 31, 771f
771:    mflr    %r11
        addi    %r11, %r11, 772f - 771b
        clrldi  %r11, %r11, 4
        mtsrr0  %r11
        li      %r11, 1
        sldi    %r11, %r11, 63
        ori     %r11, %r11, MSR_ME | MSR_LE
        mtsrr1  %r11
        rfid
772:
.endm

/*
 * The last step: hib_stub(list, stack, where to, the TLB's sets). Each page of
 * the list copied to its place, translation off (the addresses' top 4 bits
 * are ignored then). It runs from the kernel's own code: the image's is the
 * same, at the same place (hib_sum_add), so what is written over it is what is
 * there. No stack and no data until the end.
 */
        .globl hib_stub
hib_stub:
        REAL_MODE
1:      cmpdi   %r3, 0
        beq     5f
        ld      %r7, 8(%r3)             /* how many pairs */
        addi    %r8, %r3, 16
2:      cmpdi   %r7, 0
        beq     4f
        ld      %r9, 0(%r8)             /* where to, where from */
        ld      %r10, 8(%r8)
        addi    %r8, %r8, 16
        li      %r0, 256
        mtctr   %r0
3:      ld      %r11, 0(%r10)
        ld      %r12, 8(%r10)
        std     %r11, 0(%r9)
        std     %r12, 8(%r9)
        addi    %r10, %r10, 16
        addi    %r9, %r9, 16
        bdnz    3b
        addi    %r7, %r7, -1
        b       2b
4:      ld      %r3, 0(%r3)
        b       1b
5:      /* the tables are the image's now: nothing kept of the old ones (as tlb_here_all) */
        ptesync
        li      %r9, 2 << 10
        li      %r10, 0
        .long   0x7C000224 | 10 << 21 | 2 << 18 | 3 << 16 | 9 << 11
        mtctr   %r6
        b       7f
6:      addi    %r9, %r9, 1 << 12
        .long   0x7C000224 | 10 << 21 | 0 << 18 | 3 << 16 | 9 << 11
7:      bdnz    6b
        ptesync
        icbi    0, %r3
        isync
        addi    %r1, %r4, -64
        li      %r0, 0
        std     %r0, 0(%r1)
        mr      %r12, %r5
        mtsrr0  %r12
        li      %r11, 1
        sldi    %r11, %r11, 63
        ori     %r11, %r11, MSR_KERNEL & 0xFFFF
        mtsrr1  %r11
        rfid

/* hib_stop_self(args, RTAS's entry, its base): the call that does not return,
   entered as fw_enter does, with no stack and nothing kept. (Should it return
   after all, big-endian: a branch to itself) */
        .globl hib_stop_self
hib_stop_self:
        clrldi  %r3, %r3, 4
        bcl     20, 31, 1f
1:      mflr    %r10
        addi    %r10, %r10, 2f - 1b
        clrldi  %r10, %r10, 4
        mtlr    %r10
        mtsrr0  %r4
        mr      %r4, %r5
        li      %r10, MSR_ME
        mtsrr1  %r10
        sync
        rfid
2:      .long   0x00000048

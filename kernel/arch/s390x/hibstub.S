/*
 * Rainyday s390x: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
#include "asm/trap.h"

        .text
        .globl  suspend_save, suspend_jump
suspend_save:
        stmg    %r6, %r15, 0(%r2)
        lghi    %r2, 0
        br      %r14

suspend_jump:
        lmg     %r6, %r15, 0(%r2)
        lghi    %r2, 1
        br      %r14

/*
 * The last step, copied to a page of its own and entered there without
 * translation: hib_stub(list, the direct map's distance, stack, where to).
 * The list by physical address; in it are addresses of the direct map. Each
 * page of it copied to its place. Page 0 is one: the protection of the
 * lowest addresses is off meanwhile. No stack, and nothing of the kernel's.
 */
        .balign 8
        .globl  hib_stub, hib_stub_end
hib_stub:
        larl    %r1, 9f
        stctg   %c0, %c0, 0(%r1)
        lg      %r0, 0(%r1)
        nilh    %r0, 0xEFFF             /* CR0_LOW_PROT */
        stg     %r0, 8(%r1)
        lctlg   %c0, %c0, 8(%r1)
1:      ltgr    %r2, %r2
        jz      5f
        lg      %r6, 0(%r2)             /* the next node; how many pairs */
        lg      %r7, 8(%r2)
        la      %r8, 16(%r2)
2:      ltgr    %r7, %r7
        jz      4f
        lg      %r10, 0(%r8)            /* where to, where from */
        lg      %r12, 8(%r8)
        sgr     %r10, %r3
        sgr     %r12, %r3
        la      %r8, 16(%r8)
        lghi    %r11, 4096
        lghi    %r13, 4096
3:      mvcle   %r10, %r12, 0
        jo      3b
        aghi    %r7, -1
        j       2b
4:      ltgr    %r2, %r6
        jz      5f
        sgr     %r2, %r3
        j       1b
5:      lctlg   %c0, %c0, 0(%r1)
        ptlb
        lgr     %r15, %r4
        lghi    %r0, 0
        stg     %r5, 24(%r1)
        lgr     %r14, %r0
        lpswe   16(%r1)
        .balign 8
9:      .quad   0, 0
        .quad   PSW_KERNEL, 0
hib_stub_end:

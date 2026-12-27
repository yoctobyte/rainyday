/*
 * Rainyday arm: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
        .syntax unified
        .arch   armv7-a
        .arm
        .text
        .globl  suspend_save, suspend_jump
suspend_save:
        stmia   r0!, {r4-r11}
        str     sp, [r0]
        str     lr, [r0, #4]
        mov     r0, #0
        bx      lr

suspend_jump:
        ldmia   r0!, {r4-r11}
        ldr     sp, [r0]
        ldr     lr, [r0, #4]
        mov     r0, #1
        bx      lr

/*
 * The last step, copied to a page of its own and run by TTBR0:
 * hib_stub(list, tables, empty, image's tables, stack, where to), in r0-r5.
 * Each page of the list copied to its place through the direct map in
 * "tables", and cleaned out of the data cache (it may be code). The empty
 * table is loaded between two others, so that no TLB ever has both. Position
 * independent; no stack, and nothing of the kernel's, until the end. (A
 * node's numbers have 64 bits: here their low halves.)
 */
        .macro  TTBR1 pa
        mov     r12, #0
        mcrr    p15, 1, r2, r12, c2
        isb
        mcr     p15, 0, r12, c8, c3, 0  /* TLBIALLIS */
        dsb     ish
        isb
        mcrr    p15, 1, \pa, r12, c2
        isb
        .endm

        .globl  hib_stub, hib_stub_end
hib_stub:
        TTBR1   r1
1:      cmp     r0, #0
        beq     5f
        ldr     r1, [r0]                /* the next node; how many pairs */
        ldr     r6, [r0, #8]
        add     r7, r0, #16
2:      cmp     r6, #0
        beq     4f
        ldr     r8, [r7]                /* where to, where from */
        ldr     r9, [r7, #8]
        add     r7, r7, #16
        add     r10, r8, #4096
3:      ldmia   r9!, {r0, r11, r12, lr}
        stmia   r8!, {r0, r11, r12, lr}
        cmp     r8, r10
        blo     3b
        sub     r8, r8, #4096
        mrc     p15, 0, r0, c0, c0, 1   /* CTR: the smallest data cache line, bytes */
        ubfx    r0, r0, #16, #4
        mov     r11, #4
        lsl     r11, r11, r0
6:      mcr     p15, 0, r8, c7, c10, 1  /* DCCMVAC */
        add     r8, r8, r11
        cmp     r8, r10
        blo     6b
        sub     r6, r6, #1
        b       2b
4:      mov     r0, r1
        b       1b
5:      dsb     sy
        mov     r12, #0
        mcr     p15, 0, r12, c7, c1, 0  /* ICIALLUIS */
        mcr     p15, 0, r12, c7, c1, 6  /* BPIALLIS */
        dsb     ish
        TTBR1   r3
        mov     sp, r4
        mov     r11, #0
        mov     lr, #0
        bx      r5
hib_stub_end:

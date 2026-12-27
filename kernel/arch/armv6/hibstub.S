/*
 * Rainyday armv6: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
        .syntax unified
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
 * The last step, copied to a page of its own: hib_stub(list, stack, where
 * to). Each page of the list copied to its place, through the direct map;
 * then the data cache to memory (tables and code are read from there), and
 * the instruction caches and the TLB emptied. Position independent; no
 * stack, and nothing of the kernel's, until the end. (A node's numbers have
 * 64 bits: here their low halves.)
 */
        .globl  hib_stub, hib_stub_end
hib_stub:
1:      cmp     r0, #0
        beq     5f
        ldr     r5, [r0]                /* the next node; how many pairs */
        ldr     r6, [r0, #8]
        add     r7, r0, #16
2:      cmp     r6, #0
        beq     4f
        ldr     r8, [r7]                /* where to, where from */
        ldr     r9, [r7, #8]
        add     r7, r7, #16
        add     r10, r8, #4096
3:      ldmia   r9!, {r3, r4, r11, r12}
        stmia   r8!, {r3, r4, r11, r12}
        cmp     r8, r10
        blo     3b
        sub     r6, r6, #1
        b       2b
4:      mov     r0, r5
        b       1b
5:      mov     r3, #0
        mcr     p15, 0, r3, c7, c14, 0  /* the data cache: written back, and empty */
        mcr     p15, 0, r3, c7, c10, 4  /* DSB */
        .rept   4                       /* (vm.c, sync_code: erratum 411920) */
        mcr     p15, 0, r3, c7, c5, 0
        .endr
        .rept   11
        nop
        .endr
        mcr     p15, 0, r3, c7, c5, 6   /* the branch predictor */
        mcr     p15, 0, r3, c8, c7, 0   /* the TLB */
        mcr     p15, 0, r3, c7, c10, 4
        mcr     p15, 0, r3, c7, c5, 4   /* ISB */
        mov     sp, r1
        bx      r2
hib_stub_end:

/* the image's kernel again, in its own text: the domain as at boot (boot.S),
   now that nothing runs in the direct map any more */
        .globl  hib_woken
hib_woken:
        mov     r3, #0
        mov     r4, #1
        mcr     p15, 0, r4, c3, c0, 0
        mcr     p15, 0, r3, c8, c7, 0
        mcr     p15, 0, r3, c7, c10, 4
        mcr     p15, 0, r3, c7, c5, 4
        mov     r11, #0
        mov     lr, #0
        b       hib_wake

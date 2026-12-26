/*
 * Rainyday aarch64: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
        .text
        .globl suspend_save, suspend_jump
suspend_save:
        stp     x19, x20, [x0]
        stp     x21, x22, [x0, #16]
        stp     x23, x24, [x0, #32]
        stp     x25, x26, [x0, #48]
        stp     x27, x28, [x0, #64]
        stp     x29, x30, [x0, #80]
        mov     x1, sp
        str     x1, [x0, #96]
        mov     x0, xzr
        ret

suspend_jump:
        ldp     x19, x20, [x0]
        ldp     x21, x22, [x0, #16]
        ldp     x23, x24, [x0, #32]
        ldp     x25, x26, [x0, #48]
        ldp     x27, x28, [x0, #64]
        ldp     x29, x30, [x0, #80]
        ldr     x1, [x0, #96]
        mov     sp, x1
        mov     x0, #1
        ret

/*
 * The last step, copied to a page of its own and run at its physical address
 * (TTBR0): hib_stub(list, tables, empty, image's tables, stack, where to).
 * Each page of the list copied to its place through the direct map in
 * "tables", and cleaned out of the data cache (it may be code). The empty
 * table is loaded between two others, so that no TLB ever has both. Position
 * independent; no stack, and nothing of the kernel's, until the end.
 */
        .macro TTBR1 pa
        msr     ttbr1_el1, x2
        isb
        tlbi    vmalle1is
        dsb     ish
        isb
        msr     ttbr1_el1, \pa
        isb
        .endm

        .globl hib_stub, hib_stub_end
hib_stub:
        TTBR1   x1
        mrs     x6, ctr_el0
        ubfx    x6, x6, #16, #4
        mov     x7, #4
        lsl     x6, x7, x6                      /* the smallest data cache line, bytes */
1:      cbz     x0, 5f
        ldp     x7, x8, [x0]                    /* the next node; how many pairs */
        add     x9, x0, #16
2:      cbz     x8, 4f
        ldp     x10, x11, [x9], #16             /* where to, where from */
        mov     x12, x10
        add     x13, x10, #4096
3:      ldp     x14, x15, [x11], #16
        ldp     x16, x17, [x11], #16
        stp     x14, x15, [x10], #16
        stp     x16, x17, [x10], #16
        cmp     x10, x13
        b.lo    3b
6:      dc      cvac, x12
        add     x12, x12, x6
        cmp     x12, x13
        b.lo    6b
        sub     x8, x8, #1
        b       2b
4:      mov     x0, x7
        b       1b
5:      dsb     sy
        ic      ialluis
        dsb     ish
        TTBR1   x3
        mov     sp, x4
        mov     x29, xzr
        mov     x30, xzr
        br      x5
hib_stub_end:

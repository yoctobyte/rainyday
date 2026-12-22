/* Rainyday aarch64: memcpy and memset (general registers only). */
        .text
        .globl memcpy, memset
memcpy:
        mov     x3, x0
        cmp     x2, #64
        b.lo    2f
1:      ldp     x4, x5, [x1]
        ldp     x6, x7, [x1, #16]
        ldp     x8, x9, [x1, #32]
        ldp     x10, x11, [x1, #48]
        add     x1, x1, #64
        stp     x4, x5, [x3]
        stp     x6, x7, [x3, #16]
        stp     x8, x9, [x3, #32]
        stp     x10, x11, [x3, #48]
        add     x3, x3, #64
        sub     x2, x2, #64
        cmp     x2, #64
        b.hs    1b
2:      cmp     x2, #8
        b.lo    3f
        ldr     x4, [x1], #8
        str     x4, [x3], #8
        sub     x2, x2, #8
        b       2b
3:      cbz     x2, 4f
        ldrb    w4, [x1], #1
        strb    w4, [x3], #1
        sub     x2, x2, #1
        b       3b
4:      ret

memset:
        mov     x3, x0
        and     x1, x1, #0xFF
        mov     x4, #0x0101010101010101
        mul     x1, x1, x4
        cmp     x2, #64
        b.lo    2f
1:      stp     x1, x1, [x3]
        stp     x1, x1, [x3, #16]
        stp     x1, x1, [x3, #32]
        stp     x1, x1, [x3, #48]
        add     x3, x3, #64
        sub     x2, x2, #64
        cmp     x2, #64
        b.hs    1b
2:      cmp     x2, #8
        b.lo    3f
        str     x1, [x3], #8
        sub     x2, x2, #8
        b       2b
3:      cbz     x2, 4f
        strb    w1, [x3], #1
        sub     x2, x2, #1
        b       3b
4:      ret

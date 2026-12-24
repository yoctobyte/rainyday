/* Rainyday: a stand-in for a firmware with SMCCC_ARCH_WORKAROUND_1, which
   QEMU's has not (tools/smccc-test.sh). An Image for -machine
   virt,virtualization=on: started at EL2 it stays there, starts the kernel
   that follows it (2 MiB on) at EL1, and gets the kernel's SMCs (HCR_EL2.TSC).
   It answers SMCCC_VERSION, SMCCC_ARCH_FEATURES and workarounds 1 and 3 itself,
   and passes the others on to QEMU. Of workaround 1's calls the first
   and each 256th is a "W" on the serial port. */
        .text
        .globl _start
_start: b       start
        .long   0
        .quad   0                       /* text_offset */
        .quad   0x4000000               /* the room both need */
        .quad   0xA
        .quad   0, 0, 0
        .ascii  "ARM\x64"
        .long   0

start:  msr     daifset, #15
        mov     x20, x0
        /* the RAM's last 2 MiB for itself: taken off the tree's memory node (its
           reg: QEMU's base, 1 GiB, then the size), and this copied there */
        ldr     w3, [x0, #4]
        rev     w3, w3                  /* the tree's size */
        add     x3, x3, x0
        mov     x4, #0x40000000
1:      ldp     w6, w5, [x0]            /* (big-endian; aligned to 4 only) */
        rev     w5, w5
        orr     x5, x5, x6, lsl #32
        cmp     x5, x4
        b.eq    2f
        add     x0, x0, #4
        cmp     x0, x3
        b.lo    1b
        b       .
2:      ldr     w5, [x0, #12]           /* (the size is less than 4 GiB) */
        rev     w5, w5
        sub     w5, w5, #0x200000
        add     x21, x4, x5
        rev     w5, w5
        str     w5, [x0, #12]
        adr     x1, _start
        add     x22, x1, #0x200000      /* the kernel */
        mov     x2, x21
        mov     x3, #0x2000
3:      ldp     x4, x5, [x1], #16
        stp     x4, x5, [x2], #16
        subs    x3, x3, #16
        b.ne    3b
        dsb     sy
        ic      iallu
        dsb     sy
        isb
        adr     x1, 4f
        adr     x2, _start
        sub     x1, x1, x2
        add     x1, x1, x21
        br      x1
4:      adr     x1, vectors
        msr     vbar_el2, x1
        ldr     x1, =0x80080000         /* RW: EL1 is AArch64; TSC: its SMCs come here */
        msr     hcr_el2, x1
        mrs     x1, cnthctl_el2
        orr     x1, x1, #3
        msr     cnthctl_el2, x1
        msr     cntvoff_el2, xzr
        mov     x1, #0x33FF
        msr     cptr_el2, x1
        msr     mdcr_el2, xzr
        mrs     x1, midr_el1
#ifdef A75                              /* the kernel is told this CPU: open to all of them */
        ldr     x1, =0x413FD0A1
#endif
        msr     vpidr_el2, x1
        mrs     x1, mpidr_el1
        msr     vmpidr_el2, x1
        ldr     x1, =0x30D00800
        msr     sctlr_el1, x1
        mov     x1, #0x3C5
        msr     spsr_el2, x1
        msr     elr_el2, x22
        mov     x0, x20
        isb
        eret

        .balign 2048
vectors:
        .rept   8
        .balign 128
        b       .
        .endr
        .balign 128                     /* a synchronous one from EL1 */
        mrs     x18, esr_el2            /* (x18: nobody's in this kernel) */
        lsr     x18, x18, #26
        cmp     x18, #0x17              /* SMC */
        b.ne    .
        mrs     x18, elr_el2            /* (trapped, so not stepped over) */
        add     x18, x18, #4
        msr     elr_el2, x18
        b       smc
        .rept   7
        .balign 128
        b       .
        .endr

smc:    mov     w18, #0x80000000
        cmp     w0, w18
        b.eq    version
        add     w18, w18, #1
        cmp     w0, w18
        b.eq    features
        mov     w18, #0x8000
        movk    w18, #0x8000, lsl #16
        cmp     w0, w18
        b.eq    workaround
        mov     w18, #0x3FFF
        movk    w18, #0x8000, lsl #16
        cmp     w0, w18
        b.eq    history
        mov     w18, #0x000A
        movk    w18, #0x8400, lsl #16
        cmp     w0, w18
        b.ne    pass
        mov     w18, #0x80000000        /* PSCI_FEATURES: of SMCCC_VERSION */
        cmp     w1, w18
        b.ne    pass
        mov     x0, #0
        eret
pass:   smc     #0
        eret
version:
        mov     w0, #0x10001
        eret
features:
        mov     w18, #0x8000
        movk    w18, #0x8000, lsl #16
        cmp     w1, w18
        mov     w18, #0x3FFF
        movk    w18, #0x8000, lsl #16
        ccmp    w1, w18, #4, ne
        csetm   x0, ne
        eret
workaround:
        adr     x1, count
        ldr     w2, [x1]
        add     w3, w2, #1
        str     w3, [x1]
        tst     w2, #0xFF
        b.ne    1f
        mov     x1, #0x09000000
        mov     w2, #'W'
        str     w2, [x1]
1:      eret
history:                                /* WORKAROUND_3: the first is a "~" and a new line */
        adr     x1, count + 4
        ldr     w2, [x1]
        add     w3, w2, #1
        str     w3, [x1]
        cbnz    w2, 1f
        mov     x1, #0x09000000
        mov     w2, #'~'
        str     w2, [x1]
        mov     w2, #'\n'
        str     w2, [x1]
1:      eret
        .balign 8
count:  .quad   0

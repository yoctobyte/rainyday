/* Rainyday: a stand-in for a firmware with SMCCC_ARCH_WORKAROUND_1, which
   QEMU's has not (tools/smccc-test.sh). An Image for -machine
   virt,virtualization=on: started at EL2 it stays there, starts the kernel
   that follows it (2 MiB on) at EL1, and gets the kernel's SMCs (HCR_EL2.TSC).
   It answers SMCCC_VERSION, SMCCC_ARCH_FEATURES and workarounds 1 and 3 itself,
   and passes the others on to QEMU. Of workaround 1's calls the first
   and each 256th is a "W" on the serial port.
   With -DSLEEP (tools/suspendtest.sh) it has PSCI's SYSTEM_SUSPEND too, which
   QEMU has not either: refused while another CPU is on; then it waits for an
   interrupt that the controller lets through, and starts the kernel again
   where that asked, with what a machine loses by then overwritten: this CPU's
   registers, the interrupt controller, the serial port's setup. */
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
4:      mov     x23, x22                /* the kernel, with the tree */
        mov     x24, x20
        b       to_el1
        /* another CPU, which the kernel started by CPU_ON: x0 its number */
second: msr     daifset, #15
        adr     x1, starts
        add     x1, x1, x0, lsl #4
        ldp     x23, x24, [x1]
to_el1: adr     x1, vectors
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
        msr     elr_el2, x23
        mov     x0, x24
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
#ifdef SLEEP
        mov     w18, #0x000E
        movk    w18, #0xC400, lsl #16
        cmp     w0, w18
        b.eq    sleep
#endif
        mov     w18, #0x000A
        movk    w18, #0x8400, lsl #16
        cmp     w0, w18
        b.ne    pass
        mov     w18, #0x80000000        /* PSCI_FEATURES: of SMCCC_VERSION */
        cmp     w1, w18
#ifdef SLEEP
        mov     w18, #0x000E            /* and of SYSTEM_SUSPEND */
        movk    w18, #0xC400, lsl #16
        ccmp    w1, w18, #4, ne
#endif
        b.ne    pass
        mov     x0, #0
        eret
pass:   mov     w18, #0x0003            /* CPU_ON: where to and its x0 kept, and by way of here */
        movk    w18, #0xC400, lsl #16
        cmp     w0, w18
        b.ne    1f
        and     x9, x1, #7
        adr     x10, starts
        add     x10, x10, x9, lsl #4
        stp     x2, x3, [x10]
        dsb     sy
        adr     x2, second
        mov     x3, x9
1:      smc     #0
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
#ifdef SLEEP                            /* (no marks in that test's lines) */
        eret
#endif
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
#ifdef SLEEP
        .macro SAY c
        mov     x9, #0x09000000
        mov     w10, #\c
        str     w10, [x9]
        .endm
sleep:  mov     x20, x1                 /* where to, and its x0 */
        mov     x21, x2
        mov     x22, #1                 /* the others (QEMU's CPUs 1 to 7) */
1:      mov     w0, #4                  /* AFFINITY_INFO */
        movk    w0, #0xC400, lsl #16
        mov     x1, x22
        mov     x2, #0
        smc     #0
        cbnz    w0, 2f                  /* (1 off; less than 0: there is none) */
        SAY     '!'
        mov     x0, #-3                 /* DENIED */
        eret
2:      add     x22, x22, #1
        cmp     x22, #8
        b.lo    1b
        SAY     'S'
        SAY     '\n'
3:      wfi
        mrs     x0, isr_el1             /* (what is pending; the timer of EL1's, if left on, is too) */
        tbz     x0, #7, 3b
        SAY     's'
        SAY     '\n'
        /* the interrupt controller: all of it off, no priorities, no targets */
        mov     x1, #0x08000000
        mov     w2, #-1
        str     wzr, [x1]
        add     x3, x1, #0x180
        add     x4, x1, #0x400
        add     x5, x1, #0x800
        add     x6, x1, #0xC00
        mov     x8, #0
4:      str     wzr, [x4, x8, lsl #2]
        str     wzr, [x5, x8, lsl #2]
      cmp     x8, #9
        b.hs    6f
        str     w2, [x3, x8, lsl #2]
6:      cmp     x8, #18
        b.hs    7f
        str     wzr, [x6, x8, lsl #2]
7:      add     x8, x8, #1
        cmp     x8, #72
        b.lo    4b
        mrs     x0, id_aa64pfr0_el1
        ubfx    x0, x0, #24, #4
        cbz     x0, 8f
        mov     x1, #0x080A0000         /* version 3: CPU 0's own part */
        add     x1, x1, #0x10000
        str     w2, [x1, #0x180]
        b       9f
8:      mov     x1, #0x08010000         /* version 2: the CPU interface */
        str     wzr, [x1]
        str     wzr, [x1, #4]
9:      mov     x1, #0x09000000         /* the serial port: no interrupts */
        str     wzr, [x1, #0x38]
        /* the CPU */
        ldr     x0, =0x30D00800
        msr     sctlr_el1, x0
        ldr     x0, =0xDEADBEEF0000
        msr     ttbr0_el1, x0
        msr     ttbr1_el1, x0
        msr     tpidr_el1, x0
        msr     tpidr_el0, x0
        msr     tpidrro_el0, x0
        msr     sp_el0, x0
        msr     sp_el1, x0
        msr     elr_el1, x0
        msr     vbar_el1, xzr
        msr     mair_el1, xzr
        msr     tcr_el1, xzr
        msr     cpacr_el1, xzr
        msr     cntkctl_el1, xzr
        msr     cntv_ctl_el0, xzr
        msr     cntp_ctl_el0, xzr
        msr     contextidr_el1, xzr
        .irp    n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        dup     v\n\().2d, x0
        .endr
        msr     fpcr, xzr
        dsb     sy
        tlbi    alle1
        ic      iallu
        dsb     sy
        isb
        msr     elr_el2, x20
        mov     x1, #0x3C5
        msr     spsr_el2, x1
        mov     x0, x21
        ldr     x1, =0xDEADBEEF0000
        .irp    n, 2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30
        mov     x\n, x1
        .endr
        eret
#endif
        .balign 8
count:  .quad   0
        .balign 16
starts: .skip   8 * 16

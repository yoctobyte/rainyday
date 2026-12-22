/* Rainyday aarch64: the vDSO's code, copied by vdso.c into the vDSO's page:
 * position-independent, the vvar page is the page before its own (see
 * arch/x86_64/vdso.S for the page and the arithmetic: the same here, with
 * the virtual counter). And the return from a signal handler for programs
 * whose sigaction names no restorer (glibc's on arm64). */
        .text
        .balign 16
        .globl vdso_code_start, vdso_code_end
        .globl vdso_clock_gettime, vdso_gettimeofday, vdso_clock_getres, vdso_rt_sigreturn
vdso_code_start:

/* in: w2 bit 0 a coarse clock, bit 1 one since 1970. out: x3 seconds, x4
   nanoseconds; w2 0: no fast way, use the system call. x0, x1 kept */
vread:
        adr     x9, vdso_code_start
        and     x9, x9, #~4095
        sub     x9, x9, #4096                   /* the vvar page */
        movz    x10, #0xCA00
        movk    x10, #0x3B9A, lsl #16           /* 1e9 */
1:      ldr     w11, [x9]
        tbnz    w11, #0, 7f
        dmb     ishld
        ldr     w12, [x9, #4]
        cbz     w12, 8f
        ldp     x13, x14, [x9, #8]              /* base, hz */
        ldp     x15, x16, [x9, #24]             /* epoch_sec, epoch_ns */
        tbnz    w2, #0, 2f
        cbz     x14, 2f
        isb
        mrs     x5, cntvct_el0
        sub     x5, x5, x13
        udiv    x3, x5, x14                     /* sec */
        msub    x5, x3, x14, x5
        mul     x5, x5, x10
        udiv    x4, x5, x14                     /* (hz < 2^34: no overflow) */
        b       3f
2:      ldp     x5, x6, [x9, #40]               /* ticks * tick_ns */
        mul     x5, x5, x6
        udiv    x3, x5, x10
        msub    x4, x3, x10, x5
3:      tbz     w2, #1, 4f
        add     x3, x3, x15
        add     x4, x4, x16
        cmp     x4, x10
        b.lo    4f
        sub     x4, x4, x10
        add     x3, x3, #1
4:      dmb     ishld
        ldr     w12, [x9]
        cmp     w12, w11
        b.ne    1b                              /* (the kernel wrote meanwhile) */
        mov     w2, #1
        ret
7:      yield
        b       1b
8:      mov     w2, wzr
        ret

/* int clock_gettime(clockid_t, struct timespec *) */
vdso_clock_gettime:
        cmp     w0, #11
        b.hi    9f
        mov     w5, #0xbf3
        lsr     w5, w5, w0
        tbz     w5, #0, 9f
        mov     w5, #0x60
        lsr     w5, w5, w0
        and     w2, w5, #1
        mov     w5, #0x921
        lsr     w5, w5, w0
        and     w5, w5, #1
        orr     w2, w2, w5, lsl #1
        mov     x17, x30
        bl      vread
        mov     x30, x17
        cbz     w2, 9f
        stp     x3, x4, [x1]
        mov     w0, wzr
        ret
9:      mov     x8, #113
        svc     #0
        ret

/* int gettimeofday(struct timeval *, struct timezone *) */
vdso_gettimeofday:
        cbz     x0, 1f
        mov     w2, #2
        mov     x17, x30
        bl      vread
        mov     x30, x17
        cbz     w2, 9f
        mov     x5, #1000
        udiv    x4, x4, x5
        stp     x3, x4, [x0]
1:      cbz     x1, 2f
        str     xzr, [x1]
2:      mov     w0, wzr
        ret
9:      mov     x8, #169
        svc     #0
        ret

vdso_clock_getres:
        mov     x8, #114
        svc     #0
        ret

        nop                                     /* (an unwinder looks up the return address less one) */
vdso_rt_sigreturn:
        mov     x8, #139
        svc     #0
vdso_code_end:

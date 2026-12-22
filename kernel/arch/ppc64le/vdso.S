/* Rainyday ppc64le: the vDSO's code, copied by vdso.c into the vDSO's
 * page: position-independent, the vvar page is the page before its own (see
 * arch/x86_64/vdso.S for the page and the arithmetic: the same here, with
 * the time base). An error is told as a system call tells it: CR0's SO. And
 * the return from a signal handler. */
        .text
        .balign 16
        .globl vdso_code_start, vdso_code_end
        .globl vdso_clock_gettime, vdso_gettimeofday, vdso_clock_getres, vdso_time, vdso_rt_sigreturn, vdso_getcpu
vdso_code_start:

/* in: r5 bit 0 a coarse clock, bit 1 one since 1970. out: r6 seconds, r7
   nanoseconds; r5 0: no fast way, use the system call. r0, r3, r4 kept */
vread:
        mflr    %r12
        bcl     20, 31, 1f
1:      mflr    %r8
        mtlr    %r12
        clrrdi  %r8, %r8, 12
        addi    %r8, %r8, -4096                 /* the vvar page */
2:      lwz     %r9, 0(%r8)
        andi.   %r10, %r9, 1
        bne     2b
        lwsync
        lwz     %r10, 4(%r8)
        cmpwi   %r10, 0
        beq     8f
        andi.   %r10, %r5, 1
        bne     3f
        ld      %r11, 16(%r8)                   /* hz */
        cmpdi   %r11, 0
        beq     3f
        mftb    %r10
        ld      %r12, 8(%r8)                    /* base */
        sub     %r10, %r10, %r12
        divdu   %r6, %r10, %r11                 /* sec */
        mulld   %r12, %r6, %r11
        sub     %r10, %r10, %r12
        lis     %r12, 0x3B9A
        ori     %r12, %r12, 0xCA00
        mulld   %r10, %r10, %r12
        divdu   %r7, %r10, %r11                 /* (hz < 2^34: no overflow) */
        b       4f
3:      ld      %r10, 40(%r8)                   /* ticks * tick_ns */
        ld      %r11, 48(%r8)
        mulld   %r10, %r10, %r11
        lis     %r12, 0x3B9A
        ori     %r12, %r12, 0xCA00
        divdu   %r6, %r10, %r12
        mulld   %r11, %r6, %r12
        sub     %r7, %r10, %r11
4:      andi.   %r10, %r5, 2
        beq     5f
        ld      %r10, 24(%r8)                   /* epoch_sec, epoch_ns */
        add     %r6, %r6, %r10
        ld      %r10, 32(%r8)
        add     %r7, %r7, %r10
        lis     %r12, 0x3B9A
        ori     %r12, %r12, 0xCA00
        cmpld   %r7, %r12
        blt     5f
        sub     %r7, %r7, %r12
        addi    %r6, %r6, 1
5:      lwsync
        lwz     %r10, 0(%r8)
        cmpw    %r10, %r9
        bne     2b                              /* (the kernel wrote meanwhile) */
        li      %r5, 1
        blr
8:      li      %r5, 0
        blr

/* int clock_gettime(clockid_t, struct timespec *) */
vdso_clock_gettime:
        cmplwi  %r3, 11
        bgt     9f
        li      %r9, 0xBF3
        srd     %r9, %r9, %r3
        andi.   %r9, %r9, 1
        beq     9f
        li      %r9, 0x60
        srd     %r9, %r9, %r3
        andi.   %r5, %r9, 1
        li      %r9, 0x921
        srd     %r9, %r9, %r3
        andi.   %r9, %r9, 1
        sldi    %r9, %r9, 1
        or      %r5, %r5, %r9
        mflr    %r0
        bl      vread
        mtlr    %r0
        cmpdi   %r5, 0
        beq     9f
        std     %r6, 0(%r4)
        std     %r7, 8(%r4)
        li      %r3, 0
        crclr   3
        blr
9:      li      %r0, 246
        sc
        blr

/* int gettimeofday(struct timeval *, struct timezone *) */
vdso_gettimeofday:
        cmpdi   %r3, 0
        beq     1f
        li      %r5, 2
        mflr    %r0
        bl      vread
        mtlr    %r0
        cmpdi   %r5, 0
        beq     9f
        li      %r9, 1000
        divdu   %r7, %r7, %r9
        std     %r6, 0(%r3)
        std     %r7, 8(%r3)
1:      cmpdi   %r4, 0
        beq     2f
        li      %r9, 0
        std     %r9, 0(%r4)
2:      li      %r3, 0
        crclr   3
        blr
9:      li      %r0, 78
        sc
        blr

/* time_t time(time_t *) */
vdso_time:
        li      %r5, 3
        mflr    %r0
        bl      vread
        mtlr    %r0
        cmpdi   %r5, 0
        beq     9f
        cmpdi   %r3, 0
        beq     1f
        std     %r6, 0(%r3)
1:      mr      %r3, %r6
        crclr   3
        blr
9:      li      %r0, 13
        sc
        blr

vdso_clock_getres:
        li      %r0, 247
        sc
        blr

vdso_getcpu:
        li      %r0, 302
        sc
        blr

        nop                                     /* (an unwinder looks up the return address less one) */
vdso_rt_sigreturn:                              /* (the three words an unwinder knows it by) */
        addi    %r1, %r1, 128
        li      %r0, 172
        sc
        .balign 8
vdso_code_end:

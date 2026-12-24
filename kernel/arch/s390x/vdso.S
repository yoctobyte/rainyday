/* Rainyday s390x: the vDSO's code, copied by vdso.c into the vDSO's page:
 * position-independent, the vvar page is the page before its own (see
 * arch/x86_64/vdso.S for the page and the arithmetic: the same here, with
 * the TOD clock). And the return from a signal handler. */
        .text
        .balign 16
        .globl vdso_code_start, vdso_code_end
        .globl vdso_clock_gettime, vdso_gettimeofday, vdso_clock_getres, vdso_rt_sigreturn, vdso_getcpu
vdso_code_start:

/* in: r5 bit 0 a coarse clock, bit 1 one since 1970; r14 the return address.
   out: r0 seconds, r1 nanoseconds; r5 0: no fast way, use the system call.
   r2, r3 kept; r6 to r11 saved by the callers */
vread:
        larl    %r4, vread
        nill    %r4, 0xF000
        aghi    %r4, -4096              /* the vvar page */
1:      l       %r6, 0(%r4)
        tmll    %r6, 1
        jnz     1b
        bcr     14, %r0
        l       %r0, 4(%r4)
        ltr     %r0, %r0
        jz      8f
        lg      %r7, 16(%r4)            /* hz */
        tmll    %r5, 1
        jnz     2f
        ltgr    %r7, %r7
        jz      2f
        stckf   128(%r15)
        lg      %r9, 128(%r15)
        slg     %r9, 8(%r4)             /* base */
        lghi    %r8, 0
        dlgr    %r8, %r7                /* r9 seconds, r8 the rest */
        lgr     %r0, %r9
        lgfi    %r1, 1000000000
        msgr    %r8, %r1                /* (hz < 2^34: no overflow) */
        lgr     %r9, %r8
        lghi    %r8, 0
        dlgr    %r8, %r7
        lgr     %r1, %r9
        j       3f
2:      lg      %r9, 40(%r4)            /* ticks * tick_ns */
        msg     %r9, 48(%r4)
        lghi    %r8, 0
        lgfi    %r7, 1000000000
        dlgr    %r8, %r7
        lgr     %r0, %r9
        lgr     %r1, %r8
3:      tmll    %r5, 2
        jz      4f
        alg     %r0, 24(%r4)            /* epoch_sec, epoch_ns */
        alg     %r1, 32(%r4)
        clgfi   %r1, 1000000000
        jl      4f
        slgfi   %r1, 1000000000
        aghi    %r0, 1
4:      bcr     14, %r0
        c       %r6, 0(%r4)
        jne     1b                      /* (the kernel wrote meanwhile) */
        lghi    %r5, 1
        br      %r14
8:      lghi    %r5, 0
        br      %r14

/* int clock_gettime(clockid_t, struct timespec *) */
        .balign 16
vdso_clock_gettime:
        clfi    %r2, 11
        jh      9f
        lghi    %r1, 0xbf3
        srlg    %r1, %r1, 0(%r2)
        tmll    %r1, 1
        jz      9f
        lghi    %r5, 0x60
        srlg    %r5, %r5, 0(%r2)
        nilf    %r5, 1
        lghi    %r1, 0x921
        srlg    %r1, %r1, 0(%r2)
        nilf    %r1, 1
        algr    %r5, %r1
        algr    %r5, %r1
        stmg    %r6, %r15, 48(%r15)
        aghi    %r15, -160
        brasl   %r14, vread
        aghi    %r15, 160
        lmg     %r6, %r15, 48(%r15)
        ltgr    %r5, %r5
        jz      9f
        stg     %r0, 0(%r3)
        stg     %r1, 8(%r3)
        lghi    %r2, 0
        br      %r14
9:      lghi    %r1, 260
        svc     0
        br      %r14

/* int gettimeofday(struct timeval *, struct timezone *) */
        .balign 16
vdso_gettimeofday:
        ltgr    %r2, %r2
        jz      1f
        lghi    %r5, 2
        stmg    %r6, %r15, 48(%r15)
        aghi    %r15, -160
        brasl   %r14, vread
        aghi    %r15, 160
        lmg     %r6, %r15, 48(%r15)
        ltgr    %r5, %r5
        jz      9f
        stg     %r0, 0(%r2)
        lghi    %r0, 0
        lghi    %r5, 1000
        dlgr    %r0, %r5
        stg     %r1, 8(%r2)
1:      ltgr    %r3, %r3
        jz      2f
        lghi    %r0, 0
        stg     %r0, 0(%r3)
2:      lghi    %r2, 0
        br      %r14
9:      svc     78
        br      %r14

        .balign 16
vdso_clock_getres:
        lghi    %r1, 261
        svc     0
        br      %r14

        .balign 16
vdso_getcpu:
        lghi    %r1, 311
        svc     0
        br      %r14

        .balign 16
        nopr                                    /* (an unwinder looks up the return address less one) */
vdso_rt_sigreturn:
        svc     173
        .balign 8
vdso_code_end:

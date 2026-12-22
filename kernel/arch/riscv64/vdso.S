/* Rainyday riscv64: the vDSO's code, copied by vdso.c into the vDSO's page:
 * position-independent, the vvar page is the page before its own (see
 * arch/x86_64/vdso.S for the page and the arithmetic: the same here, with
 * the time CSR). And the return from a signal handler. */
        .text
        .balign 16
        .globl vdso_code_start, vdso_code_end
        .globl vdso_clock_gettime, vdso_gettimeofday, vdso_clock_getres, vdso_rt_sigreturn
        .globl vdso_getcpu, vdso_flush_icache
vdso_code_start:

/* in: a2 bit 0 a coarse clock, bit 1 one since 1970; t6 the return address.
   out: a3 seconds, a4 nanoseconds; a2 0: no fast way, use the system call.
   a0, a1 kept */
vread:
        lla     a5, vdso_code_start
        srli    a5, a5, 12
        slli    a5, a5, 12
        li      t0, 4096
        sub     a5, a5, t0                      /* the vvar page */
        li      a6, 1000000000
1:      lw      a7, 0(a5)
        andi    t0, a7, 1
        bnez    t0, 7f
        fence   r, r
        lw      t0, 4(a5)
        beqz    t0, 8f
        ld      t1, 8(a5)                       /* base */
        ld      t2, 16(a5)                      /* hz */
        ld      t3, 24(a5)                      /* epoch_sec, epoch_ns */
        ld      t4, 32(a5)
        andi    t0, a2, 1
        bnez    t0, 2f
        beqz    t2, 2f
        fence   ir, ir
        rdtime  t5
        sub     t5, t5, t1
        divu    a3, t5, t2                      /* sec */
        remu    t5, t5, t2
        mul     t5, t5, a6
        divu    a4, t5, t2                      /* (hz < 2^34: no overflow) */
        j       3f
2:      ld      t5, 40(a5)                      /* ticks * tick_ns */
        ld      t1, 48(a5)
        mul     t5, t5, t1
        divu    a3, t5, a6
        remu    a4, t5, a6
3:      andi    t0, a2, 2
        beqz    t0, 4f
        add     a3, a3, t3
        add     a4, a4, t4
        bltu    a4, a6, 4f
        sub     a4, a4, a6
        addi    a3, a3, 1
4:      fence   r, r
        lw      t0, 0(a5)
        bne     t0, a7, 1b                      /* (the kernel wrote meanwhile) */
        li      a2, 1
        jr      t6
7:      .4byte  0x0100000f                      /* pause */
        j       1b
8:      li      a2, 0
        jr      t6

/* int clock_gettime(clockid_t, struct timespec *) */
vdso_clock_gettime:
        li      t0, 11
        bgtu    a0, t0, 9f
        li      t0, 0xbf3
        srl     t0, t0, a0
        andi    t0, t0, 1
        beqz    t0, 9f
        li      t0, 0x60
        srl     t0, t0, a0
        andi    a2, t0, 1
        li      t0, 0x921
        srl     t0, t0, a0
        andi    t0, t0, 1
        slli    t0, t0, 1
        or      a2, a2, t0
        jal     t6, vread
        beqz    a2, 9f
        sd      a3, 0(a1)
        sd      a4, 8(a1)
        li      a0, 0
        ret
9:      li      a7, 113
        ecall
        ret

/* int gettimeofday(struct timeval *, struct timezone *) */
vdso_gettimeofday:
        beqz    a0, 1f
        li      a2, 2
        jal     t6, vread
        beqz    a2, 9f
        li      t0, 1000
        divu    a4, a4, t0
        sd      a3, 0(a0)
        sd      a4, 8(a0)
1:      beqz    a1, 2f
        sd      zero, 0(a1)
2:      li      a0, 0
        ret
9:      li      a7, 169
        ecall
        ret

vdso_clock_getres:
        li      a7, 114
        ecall
        ret

vdso_getcpu:
        li      a7, 168
        ecall
        ret

vdso_flush_icache:
        li      a7, 259
        ecall
        ret

        nop                                     /* (an unwinder looks up the return address less one) */
vdso_rt_sigreturn:
        li      a7, 139
        ecall
        .balign 8
vdso_code_end:

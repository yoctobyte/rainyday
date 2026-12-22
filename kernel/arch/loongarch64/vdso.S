/* Rainyday loongarch64: the vDSO's code, copied by vdso.c into the vDSO's
 * page: position-independent, the vvar page is the page before its own (see
 * arch/x86_64/vdso.S for the page and the arithmetic: the same here, with
 * the stable counter). And the return from a signal handler. */
        .text
        .balign 16
        .globl vdso_code_start, vdso_code_end
        .globl vdso_clock_gettime, vdso_gettimeofday, vdso_clock_getres, vdso_rt_sigreturn, vdso_getcpu
vdso_code_start:

/* in: a2 bit 0 a coarse clock, bit 1 one since 1970; t8 the return address.
   out: a3 seconds, a4 nanoseconds; a2 0: no fast way, use the system call.
   a0, a1 kept */
vread:
        pcaddi  $a5, 0
        srli.d  $a5, $a5, 12
        slli.d  $a5, $a5, 12
        addi.d  $a5, $a5, -2048
        addi.d  $a5, $a5, -2048                 /* the vvar page */
        li.d    $a6, 1000000000
1:      ld.w    $a7, $a5, 0
        andi    $t0, $a7, 1
        bnez    $t0, 1b
        dbar    0
        ld.w    $t0, $a5, 4
        beqz    $t0, 8f
        ld.d    $t1, $a5, 8                     /* base */
        ld.d    $t2, $a5, 16                    /* hz */
        ld.d    $t3, $a5, 24                    /* epoch_sec, epoch_ns */
        ld.d    $t4, $a5, 32
        andi    $t0, $a2, 1
        bnez    $t0, 2f
        beqz    $t2, 2f
        rdtime.d $t5, $zero
        sub.d   $t5, $t5, $t1
        div.du  $a3, $t5, $t2                   /* sec */
        mod.du  $t5, $t5, $t2
        mul.d   $t5, $t5, $a6
        div.du  $a4, $t5, $t2                   /* (hz < 2^34: no overflow) */
        b       3f
2:      ld.d    $t5, $a5, 40                    /* ticks * tick_ns */
        ld.d    $t1, $a5, 48
        mul.d   $t5, $t5, $t1
        div.du  $a3, $t5, $a6
        mod.du  $a4, $t5, $a6
3:      andi    $t0, $a2, 2
        beqz    $t0, 4f
        add.d   $a3, $a3, $t3
        add.d   $a4, $a4, $t4
        bltu    $a4, $a6, 4f
        sub.d   $a4, $a4, $a6
        addi.d  $a3, $a3, 1
4:      dbar    0
        ld.w    $t0, $a5, 0
        bne     $t0, $a7, 1b                    /* (the kernel wrote meanwhile) */
        li.w    $a2, 1
        jr      $t8
8:      move    $a2, $zero
        jr      $t8

/* int clock_gettime(clockid_t, struct timespec *) */
vdso_clock_gettime:
        li.w    $t0, 11
        bltu    $t0, $a0, 9f
        li.w    $t0, 0xbf3
        srl.d   $t0, $t0, $a0
        andi    $t0, $t0, 1
        beqz    $t0, 9f
        li.w    $t0, 0x60
        srl.d   $t0, $t0, $a0
        andi    $a2, $t0, 1
        li.w    $t0, 0x921
        srl.d   $t0, $t0, $a0
        andi    $t0, $t0, 1
        slli.d  $t0, $t0, 1
        or      $a2, $a2, $t0
        pcaddi  $t8, 2
        b       vread
        beqz    $a2, 9f
        st.d    $a3, $a1, 0
        st.d    $a4, $a1, 8
        move    $a0, $zero
        ret
9:      li.w    $a7, 113
        syscall 0
        ret

/* int gettimeofday(struct timeval *, struct timezone *) */
vdso_gettimeofday:
        beqz    $a0, 1f
        li.w    $a2, 2
        pcaddi  $t8, 2
        b       vread
        beqz    $a2, 9f
        li.w    $t0, 1000
        div.du  $a4, $a4, $t0
        st.d    $a3, $a0, 0
        st.d    $a4, $a0, 8
1:      beqz    $a1, 2f
        st.d    $zero, $a1, 0
2:      move    $a0, $zero
        ret
9:      li.w    $a7, 169
        syscall 0
        ret

vdso_clock_getres:
        li.w    $a7, 114
        syscall 0
        ret

vdso_getcpu:
        li.w    $a7, 168
        syscall 0
        ret

        nop                                     /* (an unwinder looks up the return address less one) */
vdso_rt_sigreturn:
        li.w    $a7, 139
        syscall 0
        .balign 8
vdso_code_end:

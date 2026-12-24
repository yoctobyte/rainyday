/* Rainyday riscv32: the vDSO's code (vdso.c): the return from a signal
 * handler, and two calls. No clock: glibc has none it would look for here. */
#include "asm/unistd.h"
        .text
        .balign 16
        .globl vdso_code_start, vdso_code_end, vdso_rt_sigreturn, vdso_getcpu, vdso_flush_icache
vdso_code_start:
vdso_getcpu:
        li      a7, __NR_getcpu
        ecall
        ret

vdso_flush_icache:
        li      a7, 259
        ecall
        ret

        nop                                     /* (an unwinder looks up the return address less one) */
vdso_rt_sigreturn:
        li      a7, __NR_rt_sigreturn
        ecall
        .balign 8
vdso_code_end:

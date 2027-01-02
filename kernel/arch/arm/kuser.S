/* Rainyday arm: the helpers programs find at fixed addresses below 4 GiB
   (Linux's Documentation/arch/arm/kernel_user_helpers.rst): what a program
   built for older CPUs calls for an atomic exchange, a barrier, its thread
   pointer. kuser_init (thread.c) puts this at the end of the page at
   0xFFFF0000. Any register a helper changes is named there: r0-r3, ip, lr,
   the flags. */
#include "asm/insn.h"
        .syntax unified
        .arm
        .section .rodata
        .balign 32
        .globl  kuser_code, kuser_code_end
kuser_code:
        /* 0xFFFF0F60: int cmpxchg64(const int64_t *old, const int64_t *new, volatile int64_t *p): 0 (and C set): done */
        push    {r4-r7}
        ldrd    r4, r5, [r0]
        ldrd    r6, r7, [r1]
        DMB_ISH
1:      ldrexd  r0, r1, [r2]
        eors    r3, r0, r4
        eorseq  r3, r1, r5
        strexdeq r3, r6, r7, [r2]
        teqeq   r3, #1
        beq     1b
        DMB_ISH
        rsbs    r0, r3, #0
        pop     {r4-r7}
        bx      lr
        .org    kuser_code + 0x40       /* (their addresses are fixed: too much code before one is an error here) */
barrier:                                /* 0xFFFF0FA0 */
        DMB_ISH
        bx      lr
        .org    kuser_code + 0x60
        /* 0xFFFF0FC0: int cmpxchg(int old, int new, volatile int *p) */
        DMB_ISH
1:      ldrex   r3, [r2]
        subs    r3, r3, r0
        strexeq r3, r1, [r2]
        teqeq   r3, #1
        beq     1b
        rsbs    r0, r3, #0
        b       barrier
        .org    kuser_code + 0x80
        /* 0xFFFF0FE0: void *get_tls(void) */
        mrc     p15, 0, r0, c13, c0, 3
        bx      lr
        .org    kuser_code + 0x9C
        .word   5                       /* 0xFFFF0FFC: how many of these there are */
kuser_code_end:
        /* where a handler without sa_restorer returns to (signal.c), at
           SIGRETURN_CODE: after one of sigaction's first form, of
           SA_SIGINFO's. The instructions are what gdb knows a frame by */
        .globl  sigreturn_code, sigreturn_code_end
sigreturn_code:
        mov     r7, #119                /* sigreturn */
        svc     #0
        mov     r7, #173                /* rt_sigreturn */
        svc     #0
sigreturn_code_end:

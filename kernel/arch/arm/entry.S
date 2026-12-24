/*
 * Rainyday arm: kernel entry and exit. Every way in (exception, interrupt,
 * system call) builds a struct trapframe (asm/trap.h) on the supervisor
 * mode's stack, whatever mode the CPU took it in, and every way out is
 * trap_exit. SP_svc is left past the frame, at the top of the process's
 * kernel stack, so the next entry from user mode lands there. Interrupts
 * stay masked throughout.
 */

#include "asm/trap.h"
#include "asm/insn.h"

        .syntax unified
        .arm
        .text

        /* first thing after a program's registers are safe: its branch history
           out of the predictor (flaws.c). Uses r2, r3 */
        .macro  FORGET_BRANCHES
#if __ARM_ARCH >= 7
        ldr     r2, =entry_branches
        ldr     r2, [r2]
        cmp     r2, #0
        beq     3f
        mcrmi   p15, 0, r2, c7, c5, 6   /* BPIALL */
        bmi     2f
1:      b       4f
4:      subs    r2, r2, #1
        bne     1b
2:      dsb     nsh
        isb
3:
#endif
        .endm

        .balign 32
        .globl  vectors
vectors:
        b       v_unused                /* reset */
        b       v_undef
        b       v_svc
        b       v_pabt
        b       v_dabt
        b       v_unused                /* (hypervisor calls: that mode's) */
        b       v_irq
        b       v_fiq

        /* in the exception's own mode, lr past the instruction by adj: pc
           and cpsr onto the supervisor's stack, that mode, r0..r12 */
        .macro ENTER adj
        .if \adj
        sub     lr, lr, #\adj
        .endif
        srsdb   sp!, #0x13
        cpsid   aif, #0x13
        sub     sp, sp, #8
        stmdb   sp!, {r0-r12}
        sub     sp, sp, #TF_R0
        .endm

v_undef:                                /* (pc: past the instruction; trap() steps it back, 2 or 4) */
        ENTER   0
        mov     r1, #VEC_UNDEF
        b       common
v_pabt:
        ENTER   4
        mov     r1, #VEC_PABT
        mrc     p15, 0, r2, c5, c0, 1   /* IFSR, IFAR */
        mrc     p15, 0, r3, c6, c0, 2
        b       common
v_dabt:
        ENTER   8
        mov     r1, #VEC_DABT
        mrc     p15, 0, r2, c5, c0, 0   /* DFSR, DFAR */
        mrc     p15, 0, r3, c6, c0, 0
        b       common
v_irq:
        ENTER   4
        mov     r1, #VEC_IRQ
        b       common
v_fiq:
        ENTER   4
        mov     r1, #VEC_FIQ
        b       common
v_unused:
        ENTER   0
        mov     r1, #VEC_UNUSED

common:                                 /* r1 the vector, r2 FSR, r3 FAR (or anything) */
        str     r1, [sp, #TF_VECTOR]
        str     r2, [sp, #TF_FSR]
        str     r3, [sp, #TF_FAR]
        str     r0, [sp, #TF_ORIG_R0]
        USER_MEMORY_SHUT
        ldr     r4, [sp, #TF_CPSR]
        tst     r4, #0xF
        bne     from_kernel
        add     r0, sp, #TF_SP
        stm     r0, {sp, lr}^           /* the program's */
        nop
        FORGET_BRANCHES
        mov     r11, #0
        mov     r0, sp
        bl      trap
        b       trap_exit

from_kernel:
        add     r0, sp, #TF_SIZE
        str     r0, [sp, #TF_SP]
        str     lr, [sp, #TF_LR]
        mov     r5, sp
        mov     r0, sp
        bic     sp, sp, #7              /* (C wants 8; interrupted anywhere, it may be 4) */
        bl      trap
        mov     sp, r5
        ldr     lr, [sp, #TF_LR]
        USER_MEMORY_AS_IT_WAS
        b       restore

v_svc:                                  /* (programs' only; its mode is the kernel's own) */
        srsdb   sp!, #0x13
        cpsid   aif
        sub     sp, sp, #8
        stmdb   sp!, {r0-r12}
        sub     sp, sp, #TF_R0
        mov     r1, #SYSCALL_VECTOR
        str     r1, [sp, #TF_VECTOR]
        str     r0, [sp, #TF_ORIG_R0]
        USER_MEMORY_SHUT
        add     r0, sp, #TF_SP
        stm     r0, {sp, lr}^
        nop
        FORGET_BRANCHES
        mov     r11, #0
        mov     r0, sp
        bl      syscall_dispatch
        str     r0, [sp, #TF_R0]        /* the result */
        mov     r0, sp
        bl      user_return             /* preemption, signals */

trap_exit:                              /* to user mode */
        USER_MEMORY_OPEN r0
        add     r0, sp, #TF_SP
        ldm     r0, {sp, lr}^
        nop
restore:
        clrex
        add     sp, sp, #TF_R0
        ldmia   sp!, {r0-r12}
        add     sp, sp, #8
        rfeia   sp!

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its sp in *save, continue on the stack whose sp
 * is load (r2; r3 its upper half, 0). A new thread's stack is made to
 * "return" into fork_trampoline, with its trapframe right above (thread.c,
 * arch_initial_ctx).
 */
        .globl  swtch
swtch:
        push    {r3-r11, lr}
        mov     r12, #0
        str     sp, [r0]
        str     r12, [r0, #4]
        mov     sp, r2
        pop     {r3-r11, pc}

        .globl  fork_trampoline
fork_trampoline:                        /* a new thread's first way out */
        mov     r0, sp
        bl      user_return             /* its tid (CLONE_CHILD_SETTID), signals */
        b       trap_exit

/* QEMU's exit (semihosting, -semihosting): r0 the status. Without it the HLT
   is undefined, and trap() steps over it. */
        .globl  semihost_exit, semihost_hlt
semihost_exit:
        push    {r4, lr}
        ldr     r2, =0x20026            /* ADP_Stopped_ApplicationExit */
        push    {r2, r3}
        str     r0, [sp, #4]
        mov     r1, sp
        mov     r0, #0x20               /* SYS_EXIT_EXTENDED */
semihost_hlt:
        .inst   0xE10F0070              /* hlt #0xF000 */
        add     sp, sp, #8
        pop     {r4, pc}
        .ltorg

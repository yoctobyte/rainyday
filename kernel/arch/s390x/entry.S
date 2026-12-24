/*
 * Rainyday s390x: kernel entry and exit. Every way in (program and external
 * interruption, a device's, SVC) builds a struct trapframe (asm/trap.h) on the
 * kernel stack, and every way out is trap_exit. The hardware switches to the
 * kernel's address space with the PSW, so nothing else is to be switched; the
 * CPU's own page is at LOWCORE, which the first instruction can name without
 * a register. Interruptions stay masked throughout.
 */

#include "asm/trap.h"

/* struct lowcore (asm/smp.h) */
#define LC_EXT_PARAM 0x80
#define LC_EXT_CODE  0x86
#define LC_SVC_ILC   0x89
#define LC_SVC_CODE  0x8A
#define LC_PGM_ILC   0x8D
#define LC_PGM_CODE  0x8E
#define LC_DXC       0x90
#define LC_TEID      0xA8
#define LC_IO_SCH    0xB8
#define LC_IO_PARAM  0xBC
#define LC_EXT_OLD   0x130
#define LC_SVC_OLD   0x140
#define LC_PGM_OLD   0x150
#define LC_IO_OLD    0x170
#define LC_SAVE      0x200
#define LC_ACRS      0x280
#define LC_RET       0x2C0
#define LC_KSP       0x2D0
#define LC_GUARD     0x2E0
#define LC_LIMIT     0x2E8

/* Spectre v2 (cpuinfo.c): PPA's functions 12 and 13, the CPU follows no
   branch prediction a program could have taught it, and does again */
#define LIMIT_ON     .long 0xB2E8C000
#define LIMIT_OFF    .long 0xB2E8D000

/* the frame's registers and PSW; then r13 the CPU's page */
        .macro  ENTER old
        tmy     LOWCORE + LC_LIMIT, 1   /* (the PSW with the condition code is saved) */
        jz      .Lfree\@
        LIMIT_ON
.Lfree\@:
        stmg    %r0, %r15, LOWCORE + LC_SAVE
        llilh   %r13, LOWCORE_HI
        stam    %a0, %a15, LC_ACRS(%r13)
        lam     %a0, %a1, LC_GUARD(%r13)
        lghi    %r12, 0                 /* (the callers end here) */
        tm      \old + 1(%r13), 1       /* from a program */
        jz      .Lkernel\@
        lg      %r15, LC_KSP(%r13)
        j       .Lstack\@
.Lkernel\@:
        lgr     %r12, %r15
.Lstack\@:
        aghi    %r15, -(FRAME + TF_SIZE)
        stg     %r12, 0(%r15)
        mvc     FRAME + TF_MASK(16, %r15), \old(%r13)
        mvc     FRAME + TF_X(0)(128, %r15), LC_SAVE(%r13)
        mvc     FRAME + TF_ACRS(64, %r15), LC_ACRS(%r13)
        mvc     FRAME + TF_ORIG_R2(8, %r15), LC_SAVE + 16(%r13)
        la      %r2, FRAME(%r15)
        .endm

        .text
        .balign 16
        .globl  pgm_entry, ext_entry, io_entry, svc_entry, mcheck_entry
pgm_entry:
        ENTER   LC_PGM_OLD
        llgh    %r1, LC_PGM_CODE(%r13)
        stg     %r1, TF_VECTOR(%r2)
        llgc    %r1, LC_PGM_ILC(%r13)
        st      %r1, TF_ILC(%r2)
        mvc     TF_TEID(8, %r2), LC_TEID(%r13)
        llgf    %r1, LC_DXC(%r13)
        stg     %r1, TF_PARAM(%r2)
        brasl   %r14, trap
        j       trap_exit

ext_entry:
        ENTER   LC_EXT_OLD
        lghi    %r1, VEC_EXT
        stg     %r1, TF_VECTOR(%r2)
        llgh    %r1, LC_EXT_CODE(%r13)
        st      %r1, TF_CODE(%r2)
        llgf    %r1, LC_EXT_PARAM(%r13)
        stg     %r1, TF_PARAM(%r2)
        brasl   %r14, trap
        j       trap_exit

io_entry:
        ENTER   LC_IO_OLD
        lghi    %r1, VEC_IO
        stg     %r1, TF_VECTOR(%r2)
        mvc     TF_CODE(4, %r2), LC_IO_SCH(%r13)
        llgf    %r1, LC_IO_PARAM(%r13)
        stg     %r1, TF_PARAM(%r2)
        brasl   %r14, trap
        j       trap_exit

svc_entry:
        ENTER   LC_SVC_OLD
        lghi    %r1, SYSCALL_VECTOR
        stg     %r1, TF_VECTOR(%r2)
        llgc    %r1, LC_SVC_ILC(%r13)
        st      %r1, TF_ILC(%r2)
        llgh    %r1, LC_SVC_CODE(%r13)
        ltgr    %r1, %r1
        jnz     1f
        l       %r1, TF_X(1) + 4(%r2)   /* SVC 0: the number in r1 */
1:      st      %r1, TF_CODE(%r2)
        brasl   %r14, syscall_dispatch
        stg     %r2, FRAME + TF_X(2)(%r15)      /* the result */
        la      %r2, FRAME(%r15)
        brasl   %r14, user_return       /* preemption, signals */

trap_exit:
        llilh   %r13, LOWCORE_HI
        mvc     LC_RET(16, %r13), FRAME + TF_MASK(%r15)
        tm      LC_RET + 1(%r13), 1
        jz      1f
        la      %r1, FRAME + TF_SIZE(%r15)
        stg     %r1, LC_KSP(%r13)
        tm      LC_LIMIT(%r13), 1
        jz      1f
        LIMIT_OFF
1:      lam     %a0, %a15, FRAME + TF_ACRS(%r15)
        lmg     %r0, %r15, FRAME + TF_X(0)(%r15)
        lpswe   LC_RET                  /* (no register left to name LOWCORE by: page 0, read only) */

mcheck_entry:                           /* (memory or a CPU failed: nothing to be trusted) */
        larl    %r1, 1f
        lpswe   0(%r1)
        .balign 8
1:      .quad   PSW_WAIT | PSW_64, 0x3C

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers in
 * the caller's frame, store the stack pointer in *save, continue on the stack
 * load. A new thread's frame is made to "return" into fork_trampoline, with
 * its trapframe right above (thread.c, arch_initial_ctx).
 */
        .globl  swtch
swtch:
        stmg    %r6, %r15, 48(%r15)
        stg     %r15, 0(%r2)
        lgr     %r15, %r3
        lmg     %r6, %r15, 48(%r15)
        br      %r14

        .globl  fork_trampoline
fork_trampoline:                        /* a new thread's first way out */
        la      %r2, FRAME(%r15)
        brasl   %r14, user_return       /* its tid (CLONE_CHILD_SETTID), signals */
        j       trap_exit

/* Interruptions on and wait, in one PSW: none is slept over. The interruption
   returns to halt_end, masked again (trap() takes the bits out) */
        .globl  irq_enable_and_halt, cpu_halt
irq_enable_and_halt:
        larl    %r1, 1f
        lpswe   0(%r1)
halt_end:
        br      %r14
cpu_halt:
        larl    %r1, 2f
        lpswe   0(%r1)
        .balign 8
1:      .quad   PSW_KERNEL | PSW_WAIT | PSW_EXT | PSW_IO, halt_end
2:      .quad   PSW_KERNEL | PSW_WAIT, 0

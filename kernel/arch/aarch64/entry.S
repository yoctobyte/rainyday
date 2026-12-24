/*
 * Rainyday aarch64: kernel entry and exit. Every way in (exception,
 * interrupt, system call) builds a struct trapframe (asm/trap.h) on the
 * kernel stack, and every way out is trap_exit. SP_EL1 is left past the
 * frame, at the top of the process's kernel stack, so the next entry from
 * user mode lands there. Interrupts stay masked throughout.
 */

#include "asm/trap.h"

        .macro ENTRY kind, target
        .balign 128
        sub     sp, sp, #TF_SIZE
        stp     x0, x1, [sp, #TF_X(0)]
        mov     x0, #\kind
        b       \target
        .endm

        .macro BAD
        .balign 128
        sub     sp, sp, #TF_SIZE
        stp     x0, x1, [sp, #TF_X(0)]
        mov     x0, #0xBAD
        b       from_kernel
        .endm

        .text
        .balign 2048
        .globl vectors
vectors:
        BAD                             /* on SP_EL0: never used */
        BAD
        BAD
        BAD
        ENTRY VEC_SYNC, from_kernel
        ENTRY VEC_IRQ, from_kernel
        ENTRY VEC_FIQ, from_kernel
        ENTRY VEC_SERROR, from_kernel
        ENTRY VEC_SYNC, from_user
        ENTRY VEC_IRQ, from_user
        ENTRY VEC_FIQ, from_user
        ENTRY VEC_SERROR, from_user
        BAD                             /* 32-bit programs: none run */
        BAD
        BAD
        BAD
        .balign 128

/* KPTI (0163; pti=on, vm.c). A program runs with TTBR1 at kpti_pgd, whose
   only page of the kernel is this one, and with an ASID of its own: TTBR1
   holds the ASID then (TCR_EL1.A1), the kernel's even, the program's the
   next. kpti_pgd is the page after boot_pgd: two bits of TTBR1 tell the two
   apart, so that one write changes both. These vectors stand in for the ones
   above, which they go on to. Between the two sets of tables only
   TPIDRRO_EL0 (in; a program always reads 0) and FAR_EL1 (out) are there
   to hold a register. */
#define KPTI_PGD  (1 << 12)
#define KPTI_ASID (1 << 48)

        .macro KPTI_KERNEL
        .balign 128
        b       vectors + (. - kpti_vectors)
        .endm

        .macro KPTI_USER
        .balign 128
1:      msr     tpidrro_el0, x0
        mrs     x0, ttbr1_el1
        bic     x0, x0, #KPTI_PGD
        bic     x0, x0, #KPTI_ASID
        msr     ttbr1_el1, x0
        isb
        mrs     x0, tpidrro_el0
        msr     tpidrro_el0, xzr
        b       vectors + (1b - kpti_vectors)
        .endm

        .balign 4096
        .globl kpti_vectors
kpti_vectors:
        .rept   8
        KPTI_KERNEL
        .endr
        .rept   8
        KPTI_USER
        .endr
kpti_exit:
        msr     far_el1, x30
        mrs     x30, ttbr1_el1
        orr     x30, x30, #KPTI_PGD
        orr     x30, x30, #KPTI_ASID
        msr     ttbr1_el1, x30
        isb
        mrs     x30, far_el1
        eret
        dsb     nsh                             /* (no speculation past the ERET) */
        isb
        .balign 4096

        /* x2..x30, and what the exception left in system registers; x1 the
           interrupted stack pointer, x0 the kind */
        .macro SAVE_REST
        stp     x2, x3, [sp, #TF_X(2)]
        stp     x4, x5, [sp, #TF_X(4)]
        stp     x6, x7, [sp, #TF_X(6)]
        stp     x8, x9, [sp, #TF_X(8)]
        stp     x10, x11, [sp, #TF_X(10)]
        stp     x12, x13, [sp, #TF_X(12)]
        stp     x14, x15, [sp, #TF_X(14)]
        stp     x16, x17, [sp, #TF_X(16)]
        stp     x18, x19, [sp, #TF_X(18)]
        stp     x20, x21, [sp, #TF_X(20)]
        stp     x22, x23, [sp, #TF_X(22)]
        stp     x24, x25, [sp, #TF_X(24)]
        stp     x26, x27, [sp, #TF_X(26)]
        stp     x28, x29, [sp, #TF_X(28)]
        mrs     x2, elr_el1
        mrs     x3, spsr_el1
        mrs     x4, esr_el1
        mrs     x5, far_el1
        stp     x30, x1, [sp, #TF_X(30)]        /* and TF_SP */
        stp     x2, x3, [sp, #TF_PC]            /* and TF_PSTATE */
        ldr     x6, [sp, #TF_X(0)]
        stp     x6, x0, [sp, #TF_ORIG_X0]       /* and TF_VECTOR */
        stp     x4, x5, [sp, #TF_ESR]           /* and TF_FAR */
        .endm

from_kernel:
        add     x1, sp, #TF_SIZE
        SAVE_REST
        mov     x0, sp
        bl      trap
        b       trap_exit

/* Spectre v2 by the branch history (cpu.c): w6 says how. x0 and x4 are kept */
clear_history:
        ands    w7, w6, #0x3F
        b.eq    2f
1:      b       . + 4
        subs    w7, w7, #1
        b.ne    1b
2:      hint    #22                             /* CLRBHB; nothing on a CPU without it */
        tst     w6, #0x180
        b.eq    4f
        mov     x20, x0                         /* (the call may change x0 to x3) */
        mov     w0, #0x3FFF
        movk    w0, #0x8000, lsl #16            /* SMCCC_WORKAROUND_3 */
        tbnz    w6, #8, 3f
        smc     #0
        mov     x0, x20
        b       4f
3:      hvc     #0
        mov     x0, x20
4:      dsb     nsh
        isb
        b       history_clear

from_user:
        mrs     x1, sp_el0
        SAVE_REST
        mov     x29, xzr
        adrp    x6, bhb_clear                   /* (cpu.c; no indirect branch before this is done) */
        ldr     w6, [x6, #:lo12:bhb_clear]
        cbnz    w6, clear_history
history_clear:
        cbnz    x0, 1f
        lsr     x4, x4, #26
        cmp     x4, #0x15                       /* SVC from AArch64 */
        b.eq    2f
1:      mov     x0, sp
        bl      trap
        b       trap_exit
2:      mov     x0, #SYSCALL_VECTOR
        str     x0, [sp, #TF_VECTOR]
        mov     x0, sp
        bl      syscall_dispatch
        str     x0, [sp, #TF_X(0)]              /* the result */
        mov     x0, sp
        bl      user_return                     /* preemption, signals */

trap_exit:
        ldp     x2, x3, [sp, #TF_PC]
        msr     elr_el1, x2
        msr     spsr_el1, x3
        tst     x3, #0xF
        b.ne    1f
        ldr     x1, [sp, #TF_SP]                /* (back to the kernel: SP ends where it was) */
        msr     sp_el0, x1
        adrp    x1, kpti_on
        ldr     w1, [x1, #:lo12:kpti_on]
        cmp     w1, #1                          /* (eq from here to the end: by kpti_exit) */
1:      ldp     x0, x1, [sp, #TF_X(0)]
        ldp     x2, x3, [sp, #TF_X(2)]
        ldp     x4, x5, [sp, #TF_X(4)]
        ldp     x6, x7, [sp, #TF_X(6)]
        ldp     x8, x9, [sp, #TF_X(8)]
        ldp     x10, x11, [sp, #TF_X(10)]
        ldp     x12, x13, [sp, #TF_X(12)]
        ldp     x14, x15, [sp, #TF_X(14)]
        ldp     x16, x17, [sp, #TF_X(16)]
        ldp     x18, x19, [sp, #TF_X(18)]
        ldp     x20, x21, [sp, #TF_X(20)]
        ldp     x22, x23, [sp, #TF_X(22)]
        ldp     x24, x25, [sp, #TF_X(24)]
        ldp     x26, x27, [sp, #TF_X(26)]
        ldp     x28, x29, [sp, #TF_X(28)]
        ldr     x30, [sp, #TF_X(30)]
        add     sp, sp, #TF_SIZE
        b.eq    kpti_exit
        eret
        dsb     nsh                             /* (no speculation past the ERET) */
        isb

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its sp in *save, continue on the stack whose sp
 * is load. A new thread's stack is made to "return" into fork_trampoline,
 * with its trapframe right above (thread.c, arch_initial_ctx).
 */
        .globl swtch
swtch:
        stp     x29, x30, [sp, #-96]!
        stp     x19, x20, [sp, #16]
        stp     x21, x22, [sp, #32]
        stp     x23, x24, [sp, #48]
        stp     x25, x26, [sp, #64]
        stp     x27, x28, [sp, #80]
        mov     x9, sp
        str     x9, [x0]
        mov     sp, x1
        ldp     x19, x20, [sp, #16]
        ldp     x21, x22, [sp, #32]
        ldp     x23, x24, [sp, #48]
        ldp     x25, x26, [sp, #64]
        ldp     x27, x28, [sp, #80]
        ldp     x29, x30, [sp], #96
        ret

        .globl fork_trampoline
fork_trampoline:                        /* a new thread's first way out */
        mov     x0, sp
        bl      user_return             /* its tid (CLONE_CHILD_SETTID), signals */
        b       trap_exit

/* QEMU's exit (semihosting, -semihosting): x0 the status. Without it the HLT
   is undefined, and trap() steps over it. */
        .globl semihost_exit, semihost_hlt
semihost_exit:
        stp     x29, x30, [sp, #-32]!
        mov     x2, #0x26
        movk    x2, #2, lsl #16         /* ADP_Stopped_ApplicationExit */
        stp     x2, x0, [sp, #16]
        add     x1, sp, #16
        mov     x0, #0x20               /* SYS_EXIT_EXTENDED */
semihost_hlt:
        hlt     #0xF000
        ldp     x29, x30, [sp], #32
        ret

/* PSCI: long psci_hvc(fn, a, b, c), psci_smc */
        .globl psci_hvc, psci_smc
psci_hvc:
        hvc     #0
        ret
psci_smc:
        smc     #0
        ret

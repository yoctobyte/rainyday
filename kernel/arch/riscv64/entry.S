/*
 * Rainyday riscv64: kernel entry and exit. Every way in (exception,
 * interrupt, system call) builds a struct trapframe (asm/trap.h) on the
 * kernel stack, and every way out is trap_exit. sscratch: in a program the
 * CPU's struct cpu_entry, in the kernel 0; tp the other way round.
 * Interrupts stay masked throughout.
 */

#include "asm/trap.h"

#define CPU_KSP 0
#define CPU_USP 8

        .text
        .balign 4
        .globl trap_entry
trap_entry:
        csrrw   tp, sscratch, tp
        bnez    tp, 1f
        csrr    tp, sscratch            /* from the kernel: its tp again */
        csrw    sscratch, zero
        sd      sp, (TF_X(2) - TF_SIZE)(sp)
        addi    sp, sp, -TF_SIZE
        sd      t0, TF_X(5)(sp)
        sd      tp, TF_X(4)(sp)
        j       2f
1:      sd      sp, CPU_USP(tp)
        ld      sp, CPU_KSP(tp)
        addi    sp, sp, -TF_SIZE
        sd      t0, TF_X(5)(sp)
        ld      t0, CPU_USP(tp)
        sd      t0, TF_X(2)(sp)
        csrrw   t0, sscratch, zero
        sd      t0, TF_X(4)(sp)
2:      sd      x1, TF_X(1)(sp)
        sd      x3, TF_X(3)(sp)
        .irp    n, 6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        sd      x\n, TF_X(\n)(sp)
        .endr
        li      t0, SR_SUM              /* (a fault in uaccess.S: off until it goes on) */
        csrrc   s1, sstatus, t0
        csrr    s2, sepc
        csrr    s3, scause
        csrr    s4, stval
        sd      s1, TF_STATUS(sp)
        sd      s2, TF_PC(sp)
        sd      a0, TF_ORIG_A0(sp)
        sd      s4, TF_ADDR(sp)
        li      t0, EXC_ECALL
        beq     s3, t0, 4f
        bgez    s3, 3f
        andi    s3, s3, 0x3F
        ori     s3, s3, VEC_IRQ
3:      sd      s3, TF_VECTOR(sp)
        andi    t0, s1, SR_SPP
        bnez    t0, 5f
        li      s0, 0                   /* (a program's frames are not the kernel's) */
5:      mv      a0, sp
        call    trap
        j       trap_exit
4:      addi    s2, s2, 4               /* past the ECALL */
        sd      s2, TF_PC(sp)
        li      t0, SYSCALL_VECTOR
        sd      t0, TF_VECTOR(sp)
        li      s0, 0
        mv      a0, sp
        call    syscall_dispatch
        sd      a0, TF_X(10)(sp)        /* the result */
        mv      a0, sp
        call    user_return             /* preemption, signals */

trap_exit:
        ld      s1, TF_STATUS(sp)
        ld      s2, TF_PC(sp)
        csrw    sstatus, s1
        csrw    sepc, s2
        sc.d    zero, s2, (sp)          /* (an LR/SC a trap cut in two must not succeed: any
                                           reservation gone; the pc's own place, its own value) */
        andi    t0, s1, SR_SPP
        bnez    t0, 1f                  /* to the kernel: tp is this CPU's, not the frame's */
        addi    t0, sp, TF_SIZE
        sd      t0, CPU_KSP(tp)
        csrw    sscratch, tp
        ld      tp, TF_X(4)(sp)
1:      ld      x1, TF_X(1)(sp)
        ld      x3, TF_X(3)(sp)
        .irp    n, 5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        ld      x\n, TF_X(\n)(sp)
        .endr
        ld      sp, TF_X(2)(sp)
        sret

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its sp in *save, continue on the stack whose sp
 * is load. A new thread's stack is made to "return" into fork_trampoline,
 * with its trapframe right above (thread.c, arch_initial_ctx). tp stays: it
 * is the CPU's.
 */
        .globl swtch
swtch:
        addi    sp, sp, -112
        sd      ra, 0(sp)
        sd      s0, 8(sp)
        sd      s1, 16(sp)
        .irp    n, 2,3,4,5,6,7,8,9,10,11
        sd      s\n, (8 + 8 * \n)(sp)
        .endr
        sd      sp, 0(a0)
        mv      sp, a1
        ld      ra, 0(sp)
        ld      s0, 8(sp)
        ld      s1, 16(sp)
        .irp    n, 2,3,4,5,6,7,8,9,10,11
        ld      s\n, (8 + 8 * \n)(sp)
        .endr
        addi    sp, sp, 112
        ret

        .globl fork_trampoline
fork_trampoline:                        /* a new thread's first way out */
        mv      a0, sp
        call    user_return             /* its tid (CLONE_CHILD_SETTID), signals */
        j       trap_exit

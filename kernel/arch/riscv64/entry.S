/*
 * Rainyday riscv64: kernel entry and exit. Every way in (exception,
 * interrupt, system call) builds a struct trapframe (asm/trap.h) on the
 * kernel stack, and every way out is trap_exit. sscratch: in a program the
 * CPU's struct cpu_entry, in the kernel 0; tp the other way round.
 * Interrupts stay masked throughout.
 */

#include "asm/trap.h"

#define CPU_KSP 0
#define CPU_USP REGBYTES

        .text
        .balign 4
        .globl trap_entry
trap_entry:
        csrrw   tp, sscratch, tp
        bnez    tp, 1f
        csrr    tp, sscratch            /* from the kernel: its tp again */
        csrw    sscratch, zero
        REG_S   sp, (TF_X(2) - TF_SIZE)(sp)
        addi    sp, sp, -TF_SIZE
        REG_S   t0, TF_X(5)(sp)
        REG_S   tp, TF_X(4)(sp)
        j       2f
1:      REG_S   sp, CPU_USP(tp)
        REG_L   sp, CPU_KSP(tp)
        addi    sp, sp, -TF_SIZE
        REG_S   t0, TF_X(5)(sp)
        REG_L   t0, CPU_USP(tp)
        REG_S   t0, TF_X(2)(sp)
        csrrw   t0, sscratch, zero
        REG_S   t0, TF_X(4)(sp)
2:      REG_S   x1, TF_X(1)(sp)
        REG_S   x3, TF_X(3)(sp)
        .irp    n, 6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        REG_S   x\n, TF_X(\n)(sp)
        .endr
        li      t0, SR_SUM              /* (a fault in uaccess.S: off until it goes on) */
        csrrc   s1, sstatus, t0
        csrr    s2, sepc
        csrr    s3, scause
        csrr    s4, stval
        REG_S   s1, TF_STATUS(sp)
        REG_S   s2, TF_PC(sp)
        REG_S   a0, TF_ORIG_A0(sp)
        REG_S   s4, TF_ADDR(sp)
        li      t0, EXC_ECALL
        beq     s3, t0, 4f
        bgez    s3, 3f
        andi    s3, s3, 0x3F
        ori     s3, s3, VEC_IRQ
3:      REG_S   s3, TF_VECTOR(sp)
        andi    t0, s1, SR_SPP
        bnez    t0, 5f
        li      s0, 0                   /* (a program's frames are not the kernel's) */
5:      mv      a0, sp
        call    trap
        j       trap_exit
4:      addi    s2, s2, 4               /* past the ECALL */
        REG_S   s2, TF_PC(sp)
        li      t0, SYSCALL_VECTOR
        REG_S   t0, TF_VECTOR(sp)
        li      s0, 0
        mv      a0, sp
        call    syscall_dispatch
        REG_S   a0, TF_X(10)(sp)        /* the result */
        mv      a0, sp
        call    user_return             /* preemption, signals */

trap_exit:
        REG_L   s1, TF_STATUS(sp)
        REG_L   s2, TF_PC(sp)
        csrw    sstatus, s1
        csrw    sepc, s2
        REG_SC  zero, s2, (sp)          /* (an LR/SC a trap cut in two must not succeed: any
                                           reservation gone; the pc's own place, its own value) */
        andi    t0, s1, SR_SPP
        bnez    t0, 1f                  /* to the kernel: tp is this CPU's, not the frame's */
        addi    t0, sp, TF_SIZE
        REG_S   t0, CPU_KSP(tp)
        csrw    sscratch, tp
        REG_L   tp, TF_X(4)(sp)
1:      REG_L   x1, TF_X(1)(sp)
        REG_L   x3, TF_X(3)(sp)
        .irp    n, 5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        REG_L   x\n, TF_X(\n)(sp)
        .endr
        REG_L   sp, TF_X(2)(sp)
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
        addi    sp, sp, -14 * REGBYTES
        REG_S   ra, 0(sp)
        REG_S   s0, REGBYTES(sp)
        REG_S   s1, (2 * REGBYTES)(sp)
        .irp    n, 2,3,4,5,6,7,8,9,10,11
        REG_S   s\n, ((\n + 1) * REGBYTES)(sp)
        .endr
        REG_S   sp, 0(a0)               /* (little-endian; on riscv32 its upper half stays 0) */
        mv      sp, a1
        REG_L   ra, 0(sp)
        REG_L   s0, REGBYTES(sp)
        REG_L   s1, (2 * REGBYTES)(sp)
        .irp    n, 2,3,4,5,6,7,8,9,10,11
        REG_L   s\n, ((\n + 1) * REGBYTES)(sp)
        .endr
        addi    sp, sp, 14 * REGBYTES
        ret

        .globl fork_trampoline
fork_trampoline:                        /* a new thread's first way out */
        mv      a0, sp
        call    user_return             /* its tid (CLONE_CHILD_SETTID), signals */
        j       trap_exit

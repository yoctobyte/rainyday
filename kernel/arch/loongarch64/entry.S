/*
 * Rainyday loongarch64: kernel entry and exit. Every way in (exception,
 * interrupt, system call; not the TLB's refill, boot.S) builds a struct
 * trapframe (asm/trap.h) on the kernel stack, and every way out is trap_exit.
 * KS3 has the CPU's struct cpu_entry, and in the kernel $r21. Interrupts stay
 * masked throughout.
 */

#include "asm/trap.h"
#include "loongarch.h"

#define CPU_KSP 0

        .text
        .balign 4096                    /* (EENTRY's low bits) */
        .globl trap_entry
trap_entry:
        csrwr   $t0, CSR_KS0
        csrwr   $t1, CSR_KS1
        csrrd   $t0, CSR_PRMD
        andi    $t0, $t0, 3
        move    $t1, $sp
        beqz    $t0, 1f
        csrrd   $t0, CSR_KS3
        ld.d    $sp, $t0, CPU_KSP
1:      addi.d  $sp, $sp, -TF_SIZE
        st.d    $t1, $sp, TF_X(3)
        csrrd   $t1, CSR_KS1
        csrrd   $t0, CSR_KS0
        st.d    $zero, $sp, TF_X(0)
        .irp    n, 1,2,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        st.d    $r\n, $sp, TF_X(\n)
        .endr
        csrrd   $r21, CSR_KS3
        csrrd   $s0, CSR_PRMD
        csrrd   $s1, CSR_ERA
        csrrd   $s2, CSR_ESTAT
        csrrd   $s3, CSR_BADV
        andi    $s0, $s0, 7
        st.d    $s0, $sp, TF_STATUS
        st.d    $s1, $sp, TF_PC
        st.d    $s3, $sp, TF_ADDR
        st.d    $a0, $sp, TF_ORIG_A0
        bstrpick.d $s4, $s2, 21, 16     /* the code */
        li.w    $t0, EXC_SYSCALL
        beq     $s4, $t0, 4f
        bnez    $s4, 2f
        csrrd   $t0, CSR_ECFG
        and     $t0, $t0, $s2
        bstrpick.d $t0, $t0, 12, 0
        st.d    $t0, $sp, TF_IRQS
        li.w    $s4, VEC_IRQ
2:      st.d    $s4, $sp, TF_VECTOR
        andi    $t0, $s0, 3
        beqz    $t0, 3f
        move    $fp, $zero              /* (a program's frames are not the kernel's) */
3:      move    $a0, $sp
        bl      trap
        b       trap_exit
4:      addi.d  $s1, $s1, 4             /* past the SYSCALL */
        st.d    $s1, $sp, TF_PC
        li.w    $t0, SYSCALL_VECTOR
        st.d    $t0, $sp, TF_VECTOR
        move    $fp, $zero
        move    $a0, $sp
        bl      syscall_dispatch
        st.d    $a0, $sp, TF_X(4)       /* the result */
        move    $a0, $sp
        bl      user_return             /* preemption, signals */

trap_exit:
        ld.d    $s0, $sp, TF_STATUS
        ld.d    $s1, $sp, TF_PC
        andi    $t0, $s0, 3
        csrwr   $s0, CSR_PRMD
        csrwr   $s1, CSR_ERA
        beqz    $t0, 1f
        addi.d  $t0, $sp, TF_SIZE
        st.d    $t0, $r21, CPU_KSP
        ld.d    $r21, $sp, TF_X(21)     /* (to the kernel: this CPU's, not the frame's) */
1:      .irp    n, 1,2,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,22,23,24,25,26,27,28,29,30,31
        ld.d    $r\n, $sp, TF_X(\n)
        .endr
        ld.d    $sp, $sp, TF_X(3)
        ertn                            /* (an LL's reservation ends with it) */

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its sp in *save, continue on the stack whose sp
 * is load. A new thread's stack is made to "return" into fork_trampoline,
 * with its trapframe right above (thread.c, arch_initial_ctx).
 */
        .globl swtch
swtch:
        addi.d  $sp, $sp, -96
        st.d    $ra, $sp, 0
        .irp    n, 22,23,24,25,26,27,28,29,30,31
        st.d    $r\n, $sp, (\n - 21) * 8
        .endr
        st.d    $sp, $a0, 0
        move    $sp, $a1
        ld.d    $ra, $sp, 0
        .irp    n, 22,23,24,25,26,27,28,29,30,31
        ld.d    $r\n, $sp, (\n - 21) * 8
        .endr
        addi.d  $sp, $sp, 96
        ret

        .globl fork_trampoline
fork_trampoline:                        /* a new thread's first way out */
        move    $a0, $sp
        bl      user_return             /* its tid (CLONE_CHILD_SETTID), signals */
        b       trap_exit

/* Interrupts on, wait for one, off. One that comes after they are on but
   before the CPU waits would be slept over: trap() sends such a return past
   the wait (halt_wait to halt_end) */
        .globl irq_enable_and_halt, halt_wait, halt_end
irq_enable_and_halt:
        li.w    $t0, 4
        li.w    $t1, 4
        dbar    0
        csrxchg $t0, $t1, CSR_CRMD
halt_wait:
        idle    0
halt_end:
        li.w    $t1, 4
        csrxchg $zero, $t1, CSR_CRMD
        ret

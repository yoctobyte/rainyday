/*
 * Rainyday mips: kernel entry and exit. Every way in (exception, interrupt,
 * system call; not the TLB's refill, boot.S) builds a struct trapframe
 * (asm/trap.h) on the kernel stack, and every way out is trap_exit.
 * Interrupts stay masked throughout.
 *
 * Kernel stacks are mapped memory. While EXL is set a TLB miss would come
 * here instead of to the refill, and lose the first exception's registers; so
 * those are read into cpu_entry (in the image: never a miss) and EXL
 * cleared before the stack is touched; and on the way out EXL is set, and
 * the last of the frame fetched, only after everything that could miss.
 */

#include "asm/trap.h"
#include "asm/smp.h"
#include "mips.h"

        .set    noreorder
        .set    noat

        .text
        .globl  trap_entry
trap_entry:
        lui     $k1, %hi(cpu_entry)
        addiu   $k1, $k1, %lo(cpu_entry)
        sw      $t0, CE_T0($k1)
        sw      $t1, CE_T1($k1)
        mfc0    $t0, C0_EPC
        sw      $t0, CE_EPC($k1)
        mfc0    $t0, C0_BADVADDR
        sw      $t0, CE_ADDR($k1)
        mfc0    $t0, C0_CAUSE
        sw      $t0, CE_CAUSE($k1)
        mfc0    $t0, C0_STATUS
        sw      $t0, CE_STATUS($k1)
        andi    $t1, $t0, ST_UM
        beqz    $t1, 1f
         move   $t1, $sp
        lw      $sp, CE_KSP($k1)
1:      sw      $t1, CE_SP($k1)
        lui     $t1, %hi(ST_KERNEL)     /* EXL, IE and UM off */
        andi    $t0, $t0, ST_IM
        or      $t0, $t0, $t1
        mtc0    $t0, C0_STATUS
        ehb
        /* k0 and k1 are a refill's from here on: the frame's first store may miss */
        addiu   $sp, $sp, -TF_SIZE
        sw      $zero, TF_X(0)($sp)
        .irp    n, 1,2,3,4,5,6,7,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,28,30,31
        sw      $\n, TF_X(\n)($sp)
        .endr
        sw      $zero, TF_X(26)($sp)
        sw      $zero, TF_X(27)($sp)
        lui     $t2, %hi(cpu_entry)
        addiu   $t2, $t2, %lo(cpu_entry)
        lw      $t0, CE_T0($t2)
        sw      $t0, TF_X(8)($sp)
        lw      $t0, CE_T1($t2)
        sw      $t0, TF_X(9)($sp)
        lw      $t0, CE_SP($t2)
        sw      $t0, TF_X(29)($sp)
        mflo    $t0
        sw      $t0, TF_LO($sp)
        mfhi    $t0
        sw      $t0, TF_HI($sp)
        lw      $t0, CE_ADDR($t2)
        sw      $t0, TF_ADDR($sp)
        lw      $s1, CE_EPC($t2)
        sw      $s1, TF_PC($sp)
        lw      $s0, CE_STATUS($t2)
        sw      $s0, TF_STATUS($sp)
        lw      $s2, CE_CAUSE($t2)
        sw      $s2, TF_CAUSE($sp)
        sw      $v0, TF_ORIG_V0($sp)
        sw      $a3, TF_ORIG_A3($sp)
        ext     $s3, $s2, 2, 5          /* the code */
        sw      $s3, TF_VECTOR($sp)
        andi    $t0, $s0, ST_UM
        beqz    $t0, 2f
         li     $t1, EXC_SYSCALL
        beq     $s3, $t1, 3f
         move   $fp, $zero              /* (a program's frames are not the kernel's) */
2:      jal     trap
         move   $a0, $sp
        b       trap_exit
         nop
3:      addiu   $s1, $s1, 4             /* past the SYSCALL */
        sw      $s1, TF_PC($sp)
        li      $t0, SYSCALL_VECTOR
        sw      $t0, TF_VECTOR($sp)
        jal     args_in                 /* (abi.c) */
         move   $a0, $sp
        jal     syscall_dispatch
         move   $a0, $sp
        move    $a0, $sp
        jal     syscall_result          /* v0, a3 (abi.c) */
         move   $a1, $v0
        jal     user_return             /* preemption, signals */
         move   $a0, $sp

trap_exit:
        lw      $s0, TF_STATUS($sp)
        lw      $t0, TF_LO($sp)
        mtlo    $t0
        lw      $t0, TF_HI($sp)
        mthi    $t0
        lui     $t2, %hi(cpu_entry)
        addiu   $t2, $t2, %lo(cpu_entry)
        andi    $t1, $s0, ST_UM
        beqz    $t1, 1f
         addiu  $t0, $sp, TF_SIZE
        sw      $t0, CE_KSP($t2)
1:      sw      $s0, CE_STATUS($t2)
        lw      $t0, TF_PC($sp)
        sw      $t0, CE_EPC($t2)
        lw      $t0, TF_X(29)($sp)
        sw      $t0, CE_SP($t2)
        .irp    n, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,28,30,31
        lw      $\n, TF_X(\n)($sp)
        .endr
        /* the frame is done with: nothing misses from here on */
        mfc0    $k0, C0_STATUS
        ori     $k0, $k0, ST_EXL
        mtc0    $k0, C0_STATUS
        ehb
        lui     $k1, %hi(cpu_entry)
        addiu   $k1, $k1, %lo(cpu_entry)
        lw      $k0, CE_EPC($k1)
        mtc0    $k0, C0_EPC
        lw      $k0, CE_STATUS($k1)
        ori     $k0, $k0, ST_EXL
        mtc0    $k0, C0_STATUS
        ehb
        lw      $sp, CE_SP($k1)
        eret                            /* (an LL's reservation ends with it) */

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its sp in *save, continue on the stack whose sp
 * is load (64 bits: a2 and a3, the low word last). A new thread's stack is
 * made to "return" into fork_trampoline, with its trapframe right above
 * (thread.c, arch_initial_ctx).
 */
        .globl  swtch
swtch:
        addiu   $sp, $sp, -40
        sw      $ra, 0($sp)
        .irp    n, 16,17,18,19,20,21,22,23
        sw      $\n, ((\n - 15) * 4)($sp)
        .endr
        sw      $fp, 36($sp)
        sw      $zero, 0($a0)
        sw      $sp, 4($a0)
        move    $sp, $a3
        lw      $ra, 0($sp)
        .irp    n, 16,17,18,19,20,21,22,23
        lw      $\n, ((\n - 15) * 4)($sp)
        .endr
        lw      $fp, 36($sp)
        jr      $ra
         addiu  $sp, $sp, 40

        .globl  fork_trampoline
fork_trampoline:                        /* a new thread's first way out */
        jal     user_return             /* its tid (CLONE_CHILD_SETTID), signals */
         move   $a0, $sp
        b       trap_exit
         nop

/* Interrupts on, wait for one, off. One that comes after they are on but
   before the CPU waits would be slept over: trap() sends such a return past
   the wait (halt_wait to halt_end) */
        .globl  irq_enable_and_halt, halt_wait, halt_end
irq_enable_and_halt:
        sync
        ei
halt_wait:
        ehb
        wait
halt_end:
        di
        jr      $ra
         ehb

/* void fpu_save(struct fpstate *), fpu_restore(const struct fpstate *) */
        .set    hardfloat
        .globl  fpu_save, fpu_restore
fpu_save:
        .irp    n, 0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30
        sdc1    $f\n, (\n * 4)($a0)
        .endr
        cfc1    $t0, $31
        jr      $ra
         sw     $t0, 128($a0)
fpu_restore:
        .irp    n, 0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30
        ldc1    $f\n, (\n * 4)($a0)
        .endr
        lw      $t0, 128($a0)
        jr      $ra
         ctc1   $t0, $31
/* uint32_t fpu_id(void): FIR */
        .globl  fpu_id
fpu_id:
        jr      $ra
         cfc1   $v0, $0

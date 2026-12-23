/*
 * Rainyday mips: kernel entry and exit. Every way in (exception, interrupt, system
 * call; not the TLB's refill, boot.S) builds a struct trapframe (asm/trap.h)
 * on the kernel stack, and every way out is trap_exit. In the kernel $gp has
 * the CPU's struct cpu_entry. Interrupts stay masked throughout.
 *
 * Kernel stacks are mapped memory. While EXL is set a TLB miss would come
 * here instead of to the refill, and lose the first exception's registers; so
 * those are read into the cpu_entry (in the image: never a miss) and EXL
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
        dmfc0   $k1, C0_CONTEXT
        dsrl    $k1, $k1, 26
        dsll    $k1, $k1, CPU_ENTRY_SHIFT
        lui     $k0, %hi(cpu_entries)
        daddiu  $k0, $k0, %lo(cpu_entries)
        daddu   $k1, $k1, $k0           /* k1: the cpu_entry, until the frame has all */
        sd      $t0, CE_T0($k1)
        sd      $t1, CE_T1($k1)
        dmfc0   $t0, C0_EPC
        sd      $t0, CE_EPC($k1)
        dmfc0   $t0, C0_BADVADDR
        sd      $t0, CE_ADDR($k1)
        mfc0    $t0, C0_CAUSE
        sd      $t0, CE_CAUSE($k1)
        mfc0    $t0, C0_STATUS
        sd      $t0, CE_STATUS($k1)
        andi    $t1, $t0, ST_UM
        beqz    $t1, 1f
         move   $t1, $sp
        ld      $sp, CE_KSP($k1)
1:      sd      $t1, CE_SP($k1)
        lui     $t0, %hi(ST_KERNEL)     /* EXL, IE and UM off */
        addiu   $t0, $t0, %lo(ST_KERNEL)
        mfc0    $t1, C0_STATUS
        andi    $t1, $t1, ST_IM
        or      $t0, $t0, $t1
        mtc0    $t0, C0_STATUS
        ehb
        /* k0 and k1 are a refill's from here on: the frame's first store may
           miss. $t1 has the cpu_entry over it */
        dmfc0   $t1, C0_CONTEXT
        dsrl    $t1, $t1, 26
        dsll    $t1, $t1, CPU_ENTRY_SHIFT
        lui     $t0, %hi(cpu_entries)
        daddiu  $t0, $t0, %lo(cpu_entries)
        daddu   $t1, $t1, $t0
        daddiu  $sp, $sp, -TF_SIZE
        sd      $zero, TF_X(0)($sp)
        .irp    n, 1,2,3,4,5,6,7,8,9,10,11,14,15,16,17,18,19,20,21,22,23,24,25,28,30,31
        sd      $\n, TF_X(\n)($sp)
        .endr
        sd      $zero, TF_X(26)($sp)
        sd      $zero, TF_X(27)($sp)
        move    $gp, $t1
        ld      $t0, CE_T0($gp)
        sd      $t0, TF_X(12)($sp)
        ld      $t0, CE_T1($gp)
        sd      $t0, TF_X(13)($sp)
        ld      $t0, CE_SP($gp)
        sd      $t0, TF_X(29)($sp)
        mflo    $t0
        sd      $t0, TF_LO($sp)
        mfhi    $t0
        sd      $t0, TF_HI($sp)
        ld      $t0, CE_ADDR($gp)
        sd      $t0, TF_ADDR($sp)
        ld      $s1, CE_EPC($gp)
        sd      $s1, TF_PC($sp)
        ld      $s0, CE_STATUS($gp)
        sd      $s0, TF_STATUS($sp)
        ld      $s2, CE_CAUSE($gp)
        sd      $s2, TF_CAUSE($sp)
        sd      $v0, TF_ORIG_V0($sp)
        sd      $a3, TF_ORIG_A3($sp)
        ext     $s3, $s2, 2, 5          /* the code */
        sd      $s3, TF_VECTOR($sp)
        andi    $t0, $s0, ST_UM
        beqz    $t0, 2f
         li     $t1, EXC_SYSCALL
        beq     $s3, $t1, 3f
         move   $fp, $zero              /* (a program's frames are not the kernel's) */
2:      jal     trap
         move   $a0, $sp
        b       trap_exit
         nop
3:      daddiu  $s1, $s1, 4             /* past the SYSCALL */
        sd      $s1, TF_PC($sp)
        li      $t0, SYSCALL_VECTOR
        sd      $t0, TF_VECTOR($sp)
        jal     syscall_dispatch
         move   $a0, $sp
        move    $a0, $sp
        jal     syscall_result          /* v0, a3 (abi.c) */
         move   $a1, $v0
        jal     user_return             /* preemption, signals */
         move   $a0, $sp

trap_exit:
        ld      $s0, TF_STATUS($sp)
        ld      $t0, TF_LO($sp)
        mtlo    $t0
        ld      $t0, TF_HI($sp)
        mthi    $t0
        andi    $t1, $s0, ST_UM
        beqz    $t1, 1f
         daddiu $t0, $sp, TF_SIZE
        sd      $t0, CE_KSP($gp)
1:      sd      $s0, CE_STATUS($gp)
        ld      $t0, TF_PC($sp)
        sd      $t0, CE_EPC($gp)
        ld      $t0, TF_X(29)($sp)
        sd      $t0, CE_SP($gp)
        ld      $t0, TF_X(28)($sp)
        sd      $t0, CE_T0($gp)
        .irp    n, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,30,31
        ld      $\n, TF_X(\n)($sp)
        .endr
        /* the frame is done with: nothing misses from here on */
        mfc0    $k0, C0_STATUS
        ori     $k0, $k0, ST_EXL
        mtc0    $k0, C0_STATUS
        ehb
        move    $k1, $gp
        ld      $k0, CE_EPC($k1)
        dmtc0   $k0, C0_EPC
        ld      $k0, CE_STATUS($k1)
        ori     $k0, $k0, ST_EXL
        mtc0    $k0, C0_STATUS
        ehb
        ld      $sp, CE_SP($k1)
        andi    $k0, $k0, ST_UM
        beqz    $k0, 2f                 /* (to the kernel: this CPU's $gp, not the frame's) */
         nop
        ld      $gp, CE_T0($k1)
2:      sync
        eret                            /* (an LL's reservation ends with it) */

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its sp in *save, continue on the stack whose sp
 * is load. A new thread's stack is made to "return" into fork_trampoline,
 * with its trapframe right above (thread.c, arch_initial_ctx).
 */
        .globl  swtch
swtch:
        daddiu  $sp, $sp, -80
        sd      $ra, 0($sp)
        .irp    n, 16,17,18,19,20,21,22,23
        sd      $\n, ((\n - 15) * 8)($sp)
        .endr
        sd      $fp, 72($sp)
        sd      $sp, 0($a0)
        move    $sp, $a1
        ld      $ra, 0($sp)
        .irp    n, 16,17,18,19,20,21,22,23
        ld      $\n, ((\n - 15) * 8)($sp)
        .endr
        ld      $fp, 72($sp)
        jr      $ra
         daddiu $sp, $sp, 80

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
        ehb
halt_wait:
        wait
halt_end:
        di
        jr      $ra
         ehb

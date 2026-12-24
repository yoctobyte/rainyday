/*
 * Rainyday ppc64le: kernel entry and exit. An interrupt or system call goes to
 * its address below 0x2000 with translation off (vectors, copied there by
 * prom.c): there a few registers are kept in the CPU's struct cpu_entry
 * (SPRG0), and trap_entry, translation on, builds a struct trapframe
 * (asm/trap.h) on the kernel stack. Every way out is trap_exit. In the
 * kernel r13 is the CPU's cpu_entry, r2 the one TOC. Interrupts stay masked.
 */

#include "asm/trap.h"
#include "ppc64.h"

#define CPU_KSP   0
#define CPU_TOC   8
#define CPU_ENTER 24
#define CPU_SAVE  32
#define F(x) (TF_HEAD + (x))

        .text
        .balign 256
        .globl vectors, vectors_end
vectors:
        .irp    v, 0x100,0x200,0x300,0x380,0x400,0x480,0x500,0x600,0x700,0x800,0x900,0x980,0xA00,0xB00,0xC00,0xD00,0xE00,0xE20,0xE40,0xE60,0xE80,0xEA0,0xF00,0xF20,0xF40,0xF60,0xF80,0x1000,0x1100,0x1200,0x1300,0x1400,0x1500,0x1600,0x1700,0x1800
        .org    vectors + \v - 0x100
        STORE_BARRIER
        mtsprg  1, %r13
        mfsprg  %r13, 0
        std     %r9, CPU_SAVE(%r13)
        li      %r9, \v
        b       vector_common
        .endr
        .org    vectors + 0x1900 - 0x100
vector_common:
        std     %r10, CPU_SAVE+8(%r13)
        std     %r11, CPU_SAVE+16(%r13)
        std     %r12, CPU_SAVE+24(%r13)
        mfspr   %r10, SPR_SRR0
        mfspr   %r11, SPR_SRR1
        ld      %r12, CPU_ENTER(%r13)
        mtspr   SPR_SRR0, %r12
        mfmsr   %r12
        ori     %r12, %r12, MSR_IR | MSR_DR | MSR_RI
        mtspr   SPR_SRR1, %r12
        rfid
vectors_end:

.macro  BLOCK_USER r                    /* the kernel's own accesses to a program's pages: none */
        lis     \r, AMR_BLOCKED - 0x10000
        sldi    \r, \r, 32
        mtspr   SPR_AMR, \r
        isync
.endm

        .globl trap_entry
trap_entry:
        mfcr    %r12
        std     %r12, CPU_SAVE+32(%r13)
        andi.   %r12, %r11, MSR_PR
        mr      %r12, %r1
        beq     1f
        ld      %r1, CPU_KSP(%r13)
        b       2f
1:      addi    %r1, %r1, -512          /* (what a function without a frame keeps below it) */
2:      addi    %r1, %r1, -(TF_SIZE + TF_HEAD)
        std     %r12, F(TF_X(1))(%r1)
        .irp    n, 0,2,3,4,5,6,7,8,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        std     %r\n, F(TF_X(\n))(%r1)
        .endr
        std     %r3, F(TF_ORIG_R3)(%r1)
        std     %r9, F(TF_VECTOR)(%r1)
        std     %r9, F(TF_TRAP)(%r1)
        std     %r10, F(TF_PC)(%r1)
        std     %r11, F(TF_MSR)(%r1)
        .irp    n, 9,10,11,12
        ld      %r0, CPU_SAVE + (\n - 9) * 8(%r13)
        std     %r0, F(TF_X(\n))(%r1)
        .endr
        mfsprg  %r0, 1
        std     %r0, F(TF_X(13))(%r1)
        ld      %r0, CPU_SAVE+32(%r13)
        std     %r0, F(TF_CR)(%r1)
        mflr    %r0
        std     %r0, F(TF_LR)(%r1)
        mfctr   %r0
        std     %r0, F(TF_CTR)(%r1)
        mfxer   %r0
        std     %r0, F(TF_XER)(%r1)
        mfspr   %r0, SPR_DAR
        std     %r0, F(TF_DAR)(%r1)
        mfspr   %r0, SPR_DSISR
        clrldi  %r0, %r0, 32
        std     %r0, F(TF_DSISR)(%r1)
        mfspr   %r0, SPR_AMR
        std     %r0, F(TF_AMR)(%r1)
        li      %r0, 1
        std     %r0, F(TF_SOFTE)(%r1)
        li      %r0, 0
        std     %r0, F(TF_RESULT)(%r1)
        std     %r12, 0(%r1)            /* the frames, for a dump */
        BLOCK_USER %r12
        andi.   %r0, %r11, MSR_PR
        beq     5f
        ld      %r0, CPU_FLUSH_ENTRY(%r13)      /* (what the program left in the L1 cache: CVE-2020-4788) */
        cmpldi  %r0, 1
        blt     5f
        beq     4f
        mtspr   SPR_TRIG2, %r0
        b       5f
4:      ori     %r31, %r31, 0
        ori     %r30, %r30, 0
5:      ld      %r2, CPU_TOC(%r13)
        addi    %r3, %r1, TF_HEAD
        cmpdi   %r9, SYSCALL_VECTOR
        beq     3f
        bl      trap
        nop
        b       trap_exit
3:      bl      syscall_dispatch
        nop
        std     %r3, F(TF_X(3))(%r1)    /* the result */
call_done:
        addi    %r3, %r1, TF_HEAD
        bl      user_return             /* preemption, signals */
        nop
        addi    %r3, %r1, TF_HEAD
        bl      syscall_result
        nop

/* the end of the way out. For a program, the L1 data cache is emptied first
   where the hypervisor says that the CPU needs it (Meltdown: a program could
   read what the kernel left there), the way it says, as the last thing
   before the return. */
.macro  LEAVE how
        ld      %r0, F(TF_CR)(%r1)
        mtcr    %r0
        .irp    n, 0,2,3,4,5,6,7,8,9,10,11,12,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        ld      %r\n, F(TF_X(\n))(%r1)
        .endr
        ld      %r1, F(TF_X(1))(%r1)
        STORE_BARRIER
        .if     \how == 1
        ori     %r31, %r31, 0           /* (no speculation past here) */
        ori     %r30, %r30, 0           /* the flush */
        .elseif \how == 2
        mtspr   SPR_TRIG2, %r0          /* (any value) */
        .endif
        rfid
        b       .                       /* (nor past the return) */
.endm

trap_exit:
        ld      %r10, F(TF_PC)(%r1)
        ld      %r11, F(TF_MSR)(%r1)
        mtspr   SPR_SRR0, %r10
        mtspr   SPR_SRR1, %r11
        ld      %r0, F(TF_AMR)(%r1)
        mtspr   SPR_AMR, %r0
        isync
        li      %r10, 8
        stdcx.  %r0, %r10, %r1          /* (a reservation ends here) */
        ld      %r0, F(TF_LR)(%r1)
        mtlr    %r0
        ld      %r0, F(TF_CTR)(%r1)
        mtctr   %r0
        ld      %r0, F(TF_XER)(%r1)
        mtxer   %r0
        andi.   %r0, %r11, MSR_PR
        beq     1f
        addi    %r0, %r1, TF_SIZE + TF_HEAD
        std     %r0, CPU_KSP(%r13)
        ld      %r0, CPU_FLUSH(%r13)
        ld      %r13, F(TF_X(13))(%r1)  /* (to the kernel: this CPU's, not the frame's) */
        cmpldi  %r0, 1
        beq     2f
        bgt     3f
1:      LEAVE   0
2:      LEAVE   1
3:      LEAVE   2

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its sp in *save, continue on the stack whose sp
 * is load. A new thread's stack is made to "return" into fork_trampoline,
 * with its trapframe right above (thread.c, arch_initial_ctx).
 */
        .globl swtch
swtch:
        stdu    %r1, -192(%r1)
        mflr    %r0
        std     %r0, 184(%r1)
        mfcr    %r0
        std     %r0, 176(%r1)
        .irp    n, 14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        std     %r\n, 32 + (\n - 14) * 8(%r1)
        .endr
        std     %r1, 0(%r3)
        mr      %r1, %r4
        .irp    n, 14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        ld      %r\n, 32 + (\n - 14) * 8(%r1)
        .endr
        ld      %r0, 176(%r1)
        mtcr    %r0
        ld      %r0, 184(%r1)
        mtlr    %r0
        addi    %r1, %r1, 192
        blr

        .globl fork_trampoline
fork_trampoline:                        /* a new thread's first way out: its tid (CLONE_CHILD_SETTID), signals */
        b       call_done

/* Wait for an interrupt with them on: the hypervisor's call turns them on
   and waits, unless one is there already; it comes right behind the call */
        .globl irq_enable_and_halt
irq_enable_and_halt:
        mflr    %r0
        std     %r0, 16(%r1)
        stdu    %r1, -32(%r1)
        li      %r3, H_CEDE
        sc      1
        nop
        li      %r3, MSR_RI
        mtmsrd  %r3, 1                  /* (EE off) */
        addi    %r1, %r1, 32
        ld      %r0, 16(%r1)
        mtlr    %r0
        blr

/* long hcall(op, a, b, c, d, uint64_t out[3]) */
        .globl hcall
hcall:
        std     %r8, -8(%r1)            /* (nothing comes between: trap_entry leaves 512 bytes) */
        sc      1
        ld      %r8, -8(%r1)
        cmpdi   %r8, 0
        beqlr
        std     %r4, 0(%r8)
        std     %r5, 8(%r8)
        std     %r6, 16(%r8)
        blr

/* Spectre v2 (cpuinfo.c): what a program taught the branch predictor
   forgotten. The link stack (return addresses) is filled with this code's own;
   the count cache (targets of bcctr) is emptied by a form of bcctr that is not a
   branch: BO 2 counts CTR down and is not taken while that is not 0. Where
   the hypervisor says that the CPU helps (r3 = 1) one does it, else each of
   POWER9's entries takes one, 32 bytes apart. Uses CTR, r0. */
#define BCCTR_FLUSH .long 0x4C400420
        .globl flush_branches
        .balign 32
flush_branches:
        mflr    %r0
        .rept   64
        bl      .+4
        .endr
        mtlr    %r0
        li      %r0, 0x7FFF
        mtctr   %r0
        BCCTR_FLUSH
        cmpdi   %r3, 1
        beqlr
        .rept   278
        .balign 32
        BCCTR_FLUSH
        .endr
        blr

        .globl isync_all
isync_all:                              /* code was written (the caches are kept in step by the hardware) */
        sync
        icbi    0, %r1
        sync
        isync
        blr

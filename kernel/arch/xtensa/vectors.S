/* Rainyday Xtensa: the vector table (VECBASE) and the way into the kernel.
 *
 * The windowed ABI keeps the call stack's newest frames in the register
 * file; the six window handlers move a frame to its stack (overflow) and
 * back (underflow) when CALLn/ENTRY or RETW reach a frame that is not
 * there. Their code is the ISA's standard one: a frame's a0..a3 go below
 * its callee's stack pointer, a call8/call12 frame's other registers
 * below its caller's (whose stack pointer the frame's own a1 - 12 holds).
 *
 * Every exception and level-1 interrupt (the kernel's and a program's:
 * PS.UM picks the vector, the rest is the same) builds a struct trapframe
 * below the stack pointer it interrupted, plus the 16-byte save area the
 * windowed ABI keeps under every stack pointer, and calls trap() with the
 * window overflow exceptions on: the interrupted frame's callers move to
 * their stacks as the C code needs the registers.
 *
 * Offsets: XCHAL_*_VECOFS of the ESP32-S3's core-isa.h.
 */
#include "asm/trapframe.h"

        .section .vectors, "ax"
        .align 1024
        .global _vector_table
_vector_table:

        .org 0x000
_WindowOverflow4:
        s32e    a0, a5, -16
        s32e    a1, a5, -12
        s32e    a2, a5, -8
        s32e    a3, a5, -4
        rfwo

        .org 0x040
_WindowUnderflow4:
        l32e    a0, a5, -16
        l32e    a1, a5, -12
        l32e    a2, a5, -8
        l32e    a3, a5, -4
        rfwu

        .org 0x080
_WindowOverflow8:
        s32e    a0, a9, -16
        l32e    a0, a1, -12
        s32e    a1, a9, -12
        s32e    a2, a9, -8
        s32e    a3, a9, -4
        s32e    a4, a0, -32
        s32e    a5, a0, -28
        s32e    a6, a0, -24
        s32e    a7, a0, -20
        rfwo

        .org 0x0C0
_WindowUnderflow8:
        l32e    a1, a9, -12
        l32e    a0, a9, -16
        l32e    a7, a1, -12
        l32e    a2, a9, -8
        l32e    a4, a7, -32
        l32e    a3, a9, -4
        l32e    a5, a7, -28
        l32e    a6, a7, -24
        l32e    a7, a7, -20
        rfwu

        .org 0x100
_WindowOverflow12:
        s32e    a0, a13, -16
        l32e    a0, a1, -12
        s32e    a1, a13, -12
        s32e    a2, a13, -8
        s32e    a3, a13, -4
        s32e    a4, a0, -48
        s32e    a5, a0, -44
        s32e    a6, a0, -40
        s32e    a7, a0, -36
        s32e    a8, a0, -32
        s32e    a9, a0, -28
        s32e    a10, a0, -24
        s32e    a11, a0, -20
        rfwo

        .org 0x140
_WindowUnderflow12:
        l32e    a1, a13, -12
        l32e    a0, a13, -16
        l32e    a11, a1, -12
        l32e    a2, a13, -8
        l32e    a4, a11, -48
        l32e    a8, a11, -32
        l32e    a3, a13, -4
        l32e    a5, a11, -44
        l32e    a6, a11, -40
        l32e    a7, a11, -36
        l32e    a9, a11, -28
        l32e    a10, a11, -24
        l32e    a11, a11, -20
        rfwu

/* levels 2..5, debug, NMI: nothing is routed there; stop where a debugger sees it */
        .org 0x180
_Level2Vector:
        j       _Level2Vector
        .org 0x1C0
_Level3Vector:
        j       _Level3Vector
        .org 0x200
_Level4Vector:
        j       _Level4Vector
        .org 0x240
_Level5Vector:
        j       _Level5Vector
        .org 0x280
_DebugVector:
        j       _DebugVector
        .org 0x2C0
_NMIVector:
        j       _NMIVector

        .org 0x300
_KernelExceptionVector:
        wsr     a0, excsave1
        j       exc_entry

        .org 0x340
_UserExceptionVector:
        wsr     a0, excsave1
        j       user_entry

        .org 0x3C0
_DoubleExceptionVector:
        j       _DoubleExceptionVector  /* an exception in the entry path itself */

        .org 0x400

/* ---- the common entry, a0 in EXCSAVE1 ----
 *
 * The frame goes 16 bytes below the interrupted stack pointer (those 16
 * belong to the interrupted function's caller: its registers land there
 * if the handler's calls spill it). The interrupted window keeps its own
 * a1, so every spill of an older frame finds the right stack; trap_tramp's
 * ENTRY makes the frame its own, and trap() runs below it. */
/* everything the trap changes or C may, into the frame at a0 (a0 itself
   is in EXCSAVE1) */
        .macro SAVE_FRAME
        s32i    a2, a0, TF_A + 8
        s32i    a3, a0, TF_A + 12
        s32i    a4, a0, TF_A + 16
        s32i    a5, a0, TF_A + 20
        s32i    a6, a0, TF_A + 24
        s32i    a7, a0, TF_A + 28
        s32i    a8, a0, TF_A + 32
        s32i    a9, a0, TF_A + 36
        s32i    a10, a0, TF_A + 40
        s32i    a11, a0, TF_A + 44
        s32i    a12, a0, TF_A + 48
        s32i    a13, a0, TF_A + 52
        s32i    a14, a0, TF_A + 56
        s32i    a15, a0, TF_A + 60
        rsr     a2, excsave1
        s32i    a2, a0, TF_A + 0
        s32i    a1, a0, TF_A + 4
        rsr     a2, epc1
        s32i    a2, a0, TF_PC
        rsr     a2, ps
        s32i    a2, a0, TF_PS           /* (EXCM set: what rfe wants back) */
        rsr     a2, sar
        s32i    a2, a0, TF_SAR
        rsr     a2, exccause
        s32i    a2, a0, TF_EXCCAUSE
        rsr     a2, excvaddr
        s32i    a2, a0, TF_EXCVADDR
        rsr     a2, lbeg
        s32i    a2, a0, TF_LBEG
        rsr     a2, lend
        s32i    a2, a0, TF_LEND
        rsr     a2, lcount
        s32i    a2, a0, TF_LCOUNT
        movi    a2, 0
        wsr     a2, lcount              /* no loop runs on in the handler */
        s32i    a2, a0, TF_VECTOR

        .endm

        .section .entry.text, "ax"
        .literal_position
        .align 4
exc_entry:
        addi    a0, a1, -TF_FRAME       /* a0: the frame */
        SAVE_FRAME
        /* C: window overflows on, level-1 interrupts masked */
        movi    a2, PS_WOE | PS_INTLEVEL_KERNEL
        wsr     a2, ps
        rsync
        movi    a8, trap_tramp
        callx4  a8

        /* back in the interrupted window: a1 as it was */
exc_return:
        addi    a0, a1, -TF_FRAME
        rsil    a2, 15
        l32i    a2, a0, TF_PS
        wsr     a2, ps                  /* EXCM again: EPC1 is safe from here */
        rsync
        l32i    a2, a0, TF_PC
        wsr     a2, epc1
        l32i    a2, a0, TF_SAR
        wsr     a2, sar
        l32i    a2, a0, TF_LBEG
        wsr     a2, lbeg
        l32i    a2, a0, TF_LEND
        wsr     a2, lend
        l32i    a2, a0, TF_LCOUNT
        wsr     a2, lcount
        l32i    a2, a0, TF_A + 8
        l32i    a3, a0, TF_A + 12
        l32i    a4, a0, TF_A + 16
        l32i    a5, a0, TF_A + 20
        l32i    a6, a0, TF_A + 24
        l32i    a7, a0, TF_A + 28
        l32i    a8, a0, TF_A + 32
        l32i    a9, a0, TF_A + 36
        l32i    a10, a0, TF_A + 40
        l32i    a11, a0, TF_A + 44
        l32i    a12, a0, TF_A + 48
        l32i    a13, a0, TF_A + 52
        l32i    a14, a0, TF_A + 56
        l32i    a15, a0, TF_A + 60
        l32i    a1, a0, TF_A + 4
        l32i    a0, a0, TF_A + 0
        rfe

/* ---- from a program: onto its kernel stack ----
 *
 * The frame goes at the top of the thread's kernel stack (its p->tf). The
 * program's older frames still in the register file go to its own stack
 * first (a chain of call12s, as swtch does, but behind a call4: a frame
 * that calls with call12 needs a save area of 48 bytes in its own stack
 * frame, which the program's frame need not have),
 * so that only the interrupted window is live when its a1 is pointed at
 * the kernel stack: no spill of a program's frame lands on the kernel's
 * stack, and the program's returns find them where they belong. */
        .align 4
user_entry:
        movi    a0, xtensa_kernel_stack
        l32i    a0, a0, 0
        addi    a0, a0, -TF_SIZE        /* a0: the frame, p->tf */
        SAVE_FRAME
        movi    a2, PS_WOE | PS_INTLEVEL_KERNEL
        wsr     a2, ps                  /* (EXCM off: the spills below are exceptions) */
        rsync
        mov     a2, a0                  /* (call4 keeps a2, a3) */
        call4   user_spill
        addi    a1, a2, TF_FRAME        /* trap_tramp's ENTRY puts its frame at the frame */
        movi    a8, trap_tramp
        callx4  a8
        j       exc_return

/* (call4) the program's frames but the interrupted one to its stack; this
   frame and the chain's are below the program's stack pointer, where its
   ABI lets them be */
        .align 4
user_spill:
        entry   a1, 48
        movi    a14, 5
        call12  spill_chain
        retw

/* called (call4) from the interrupted window: the frame is this one's */
        .align 4
trap_tramp:
        entry   a1, TF_FRAME            /* a1 = the frame */
        mov     a6, a1
        movi    a8, trap
        callx4  a8                      /* trap(tf) */
        retw

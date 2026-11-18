/* Rainyday Xtensa: the first instructions, the kernel's context switch and a
 * new process's first return. Windowed ABI throughout (the bootloader
 * calls us that way, and so does C).
 */
#include "asm/trapframe.h"

#include "asm/unistd.h"
        .section .entry.text, "ax"
        .literal_position

/* The bootloader calls this as a C function on the ROM's stack, with its
   own frames below us in the register file. We never return: forget them,
   clear .bss, take our own stack and vectors, and go to C. */
        .global call_start_cpu0
        .align 4
call_start_cpu0:
        entry   a1, 32
        movi    a2, PS_INTLEVEL_KERNEL | PS_WOE
        wsr     a2, ps                  /* masked; no UM: the kernel's vector */
        rsync
        movi    a2, _vector_table
        wsr     a2, vecbase
        movi    a2, _bss_start          /* (the bootloader copies, it does not clear) */
        movi    a3, _bss_end
        movi    a4, 0
1:      bgeu    a2, a3, 2f
        s32i    a4, a2, 0
        addi    a2, a2, 4
        j       1b
2:      rsr     a2, windowbase          /* only this frame is live */
        ssl     a2
        movi    a3, 1
        sll     a3, a3
        wsr     a3, windowstart
        rsync
        movi    a1, boot_stack_top
        movi    a8, xtensa_start        /* (C, start.c; never returns) */
        callx4  a8
3:      j       3b

/* Spill every live frame but the caller's to its stack: a chain of call12s
   deep enough to rotate through the whole register file (16 windows of
   four), each ENTRY overflowing what is in its way. a2: how deep. */
        .global spill_chain
        .align 4
spill_chain:
        entry   a1, 48                  /* a call12 frame: 16 + the 32-byte extra save area its overflow uses */
        beqz    a2, 1f
        addi    a14, a2, -1
        call12  spill_chain
1:      retw

/* swtch(uint64_t *save, uint64_t load): save this thread's kernel stack
   pointer in *save and continue the one saved as load. The frames below
   us go to the stack first, so the other thread finds only its own in the
   register file; our return address is kept in our frame. A frame's
   caller's a0..a3 sit in the 16 bytes below its stack pointer, where the
   underflow on our return looks for them. */
        .global swtch
        .align 4
swtch:
        entry   a1, 48                  /* (it calls with call12: see spill_chain) */
        rsil    a8, PS_INTLEVEL_KERNEL  /* (an interrupt in between would build on half a switch) */
        movi    a14, 5
        call12  spill_chain
        s32i    a0, a1, 0               /* our return address */
        s32i    a8, a1, 4               /* and the PS to give back */
        s32i    a1, a2, 0               /* *save: the stack pointer, high word 0 */
        movi    a3, 0
        s32i    a3, a2, 4
        mov     a1, a4                  /* the other thread's (load: a4/a5) */
        rsr     a2, windowbase
        ssl     a2
        movi    a3, 1
        sll     a3, a3
        wsr     a3, windowstart         /* our caller comes back from its stack */
        rsync
        l32i    a0, a1, 0
        l32i    a8, a1, 4
        wsr     a8, ps
        rsync
        retw

/* A new process's first switch "returns" here as if from a call4: a2 is
   its trap frame (arch_initial_ctx put it in the save area). */
        .global fork_trampoline
        .align 4
fork_trampoline:
        mov     a6, a2
        movi    a8, fork_return         /* (thread.c: user_return, then out through the frame) */
        callx4  a8
1:      j       1b

/* trap_return(tf): leave the kernel through tf (a new process, an exec),
   never returning. The frames of the kernel are dropped. */
        .global trap_return
        .align 4
trap_return:
        entry   a1, 16
        rsil    a3, 15
        rsr     a3, windowbase
        ssl     a3
        movi    a4, 1
        sll     a4, a4
        wsr     a4, windowstart
        rsync
        mov     a0, a2                  /* a0: the frame from here */
        l32i    a2, a0, TF_PS
        wsr     a2, ps                  /* (EXCM set: rfe clears it) */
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

/* probe_rw32(addr, value): store value at addr and load it back; 0 if both
   went through, -1 if either faulted (trap() sends a fault at
   probe_store or probe_load to probe_fail). For memory that may not be
   there, PSRAM's pages beyond the chip. */
        .global probe_rw32, probe_store, probe_load, probe_fail
        .align 4
probe_rw32:
        entry   a1, 16
probe_store:
        s32i    a3, a2, 0
        memw
probe_load:
        l32i    a4, a2, 0
        movi    a2, 0
        retw
probe_fail:
        movi    a2, -1
        retw

/* the kernel's first stack, in .bss (cleared above before it is used);
   main.c measures how much of it was used */
/* a signal handler returns here when it has no sa_restorer (Linux puts
   this on the stack; here a stack cannot run code): rt_sigreturn, in the
   window the handler was called from */
        .align 4
        .global sigreturn_tramp
sigreturn_tramp:
        movi    a2, __NR_rt_sigreturn
        syscall

        .section .bss
        .align 16
        .global boot_stack
boot_stack:
        .skip 16384
        .global boot_stack_top
boot_stack_top:

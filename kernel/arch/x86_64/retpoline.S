/* Rainyday x86-64: retpolines (0163: Spectre v2). The gcc build compiles
   every indirect call and jump in C as a call to __x86_indirect_thunk_REG
   (-mindirect-branch=thunk-extern -mindirect-branch-register; clang's
   -mretpoline-external-thunk names them the same): the target goes onto
   the stack and a RET takes it, so the indirect branch predictor, which
   another program may have trained, is never asked. A speculated RET
   lands in the PAUSE/LFENCE loop. Linux's arch/x86/lib/retpoline.S.

   rsb_fill: 32 calls whose returns are never taken fill the return stack
   buffer with harmless entries, so a RET after a switch cannot underflow
   into the indirect predictor or use another program's entries (Linux's
   RSB filling at a context switch). Kernel mode, interrupts off. */

    .text

.macro THUNK reg
    .globl __x86_indirect_thunk_\reg
    .type __x86_indirect_thunk_\reg, @function
    .balign 32
__x86_indirect_thunk_\reg:
    call 1f
2:  pause
    lfence
    jmp 2b
1:  movq %\reg, (%rsp)
    ret
.endm

    THUNK rax
    THUNK rbx
    THUNK rcx
    THUNK rdx
    THUNK rsi
    THUNK rdi
    THUNK rbp
    THUNK r8
    THUNK r9
    THUNK r10
    THUNK r11
    THUNK r12
    THUNK r13
    THUNK r14
    THUNK r15

    .globl cpu_rsb_fill
    .type cpu_rsb_fill, @function
    .balign 16
cpu_rsb_fill:
    movl $16, %ecx
1:  call 2f
3:  pause
    lfence
    jmp 3b
2:  call 4f
5:  pause
    lfence
    jmp 5b
4:  decl %ecx
    jnz 1b
    addq $(32 * 8), %rsp
    lfence
    ret

    .section .rodata
    .globl kernel_retpolines
    .balign 4
kernel_retpolines:
    .long 1

/*
 * Gibux x86-64: kernel entry and exit.
 *
 * Every way into the kernel (exception, interrupt, syscall) builds a struct
 * trapframe (trap.h) on the kernel stack and every way out is trap_return,
 * which pops it and does iretq. One frame, one exit path.
 */

#include "layout.h"

#define SYSCALL_VECTOR 0x100

        .macro PUSH_REGS
        pushq %rax
        pushq %rbx
        pushq %rcx
        pushq %rdx
        pushq %rsi
        pushq %rdi
        pushq %rbp
        pushq %r8
        pushq %r9
        pushq %r10
        pushq %r11
        pushq %r12
        pushq %r13
        pushq %r14
        pushq %r15
        .endm

        .macro POP_REGS
        popq %r15
        popq %r14
        popq %r13
        popq %r12
        popq %r11
        popq %r10
        popq %r9
        popq %r8
        popq %rbp
        popq %rdi
        popq %rsi
        popq %rdx
        popq %rcx
        popq %rbx
        popq %rax
        .endm

        /* Exceptions: the CPU pushes an error code for some vectors only;
           the others push 0 so the frame is the same shape. */
        .macro ISR_NOERR n
        .globl isr\n
isr\n:
        pushq $0
        pushq $\n
        jmp trap_common
        .endm

        .macro ISR_ERR n
        .globl isr\n
isr\n:
        pushq $\n
        jmp trap_common
        .endm

        .text
        ISR_NOERR 0
        ISR_NOERR 1
        ISR_NOERR 2
        ISR_NOERR 3
        ISR_NOERR 4
        ISR_NOERR 5
        ISR_NOERR 6
        ISR_NOERR 7
        ISR_ERR   8
        ISR_NOERR 9
        ISR_ERR   10
        ISR_ERR   11
        ISR_ERR   12
        ISR_ERR   13
        ISR_ERR   14
        ISR_NOERR 15
        ISR_NOERR 16
        ISR_ERR   17
        ISR_NOERR 18
        ISR_NOERR 19
        ISR_NOERR 20
        ISR_ERR   21
        ISR_NOERR 22
        ISR_NOERR 23
        ISR_NOERR 24
        ISR_NOERR 25
        ISR_NOERR 26
        ISR_NOERR 27
        ISR_NOERR 28
        ISR_ERR   29
        ISR_ERR   30
        ISR_NOERR 31
        /* the 16 legacy IRQs, remapped by irq.c to vectors 32..47 */
        ISR_NOERR 32
        ISR_NOERR 33
        ISR_NOERR 34
        ISR_NOERR 35
        ISR_NOERR 36
        ISR_NOERR 37
        ISR_NOERR 38
        ISR_NOERR 39
        ISR_NOERR 40
        ISR_NOERR 41
        ISR_NOERR 42
        ISR_NOERR 43
        ISR_NOERR 44
        ISR_NOERR 45
        ISR_NOERR 46
        ISR_NOERR 47
        /* the CPUs' messages to each other (48..62) and the APIC's spurious vector */
        ISR_NOERR 48
        ISR_NOERR 49
        ISR_NOERR 50
        ISR_NOERR 51
        ISR_NOERR 52
        ISR_NOERR 53
        ISR_NOERR 54
        ISR_NOERR 55
        ISR_NOERR 56
        ISR_NOERR 57
        ISR_NOERR 58
        ISR_NOERR 59
        ISR_NOERR 60
        ISR_NOERR 61
        ISR_NOERR 62
        ISR_NOERR 63

        /* isr_table[n] = isrN, for cpu.c to fill the IDT */
        .section .rodata
        .balign 8
        .globl isr_table
isr_table:
        .quad isr0, isr1, isr2, isr3, isr4, isr5, isr6, isr7
        .quad isr8, isr9, isr10, isr11, isr12, isr13, isr14, isr15
        .quad isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23
        .quad isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31
        .quad isr32, isr33, isr34, isr35, isr36, isr37, isr38, isr39
        .quad isr40, isr41, isr42, isr43, isr44, isr45, isr46, isr47
        .quad isr48, isr49, isr50, isr51, isr52, isr53, isr54, isr55
        .quad isr56, isr57, isr58, isr59, isr60, isr61, isr62, isr63

        .text
trap_common:
        cld
        PUSH_REGS
        movq %rsp, %rdi
        call trap
        jmp trap_exit

/*
 * SYSCALL: the CPU put the user RIP in RCX and RFLAGS in R11, masked IF
 * (MSR_FMASK), and left RSP on the user stack. One CPU, interrupts off: the
 * two scratch words below are safe. Arguments: RDI RSI RDX R10 R8 R9,
 * number in RAX, result back in RAX.
 */
        .globl syscall_entry
syscall_entry:
        movq %rsp, syscall_user_rsp(%rip)
        movq syscall_kernel_rsp(%rip), %rsp
        pushq $USER_DS                  /* ss */
        pushq syscall_user_rsp(%rip)    /* rsp */
        pushq %r11                      /* rflags */
        pushq $USER_CS                  /* cs */
        pushq %rcx                      /* rip */
        pushq $0                        /* error */
        pushq $SYSCALL_VECTOR           /* vector */
        cld
        PUSH_REGS
        movq %rsp, %rdi
        call syscall_dispatch
        movq %rax, 14 * 8(%rsp)         /* the frame's rax: the result */
        movq %rsp, %rdi
        call user_return                /* preemption, signals */
        jmp trap_exit

        .globl trap_return
trap_return:                            /* (struct trapframe *tf) */
        movq %rdi, %rsp
trap_exit:
        POP_REGS
        addq $16, %rsp                  /* vector, error */
        iretq

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its rsp in *save, continue on the stack whose rsp
 * is load. A new process's stack is made to "return" into fork_trampoline,
 * with its trapframe right above.
 */
        .globl swtch
swtch:
        pushq %rbp
        pushq %rbx
        pushq %r12
        pushq %r13
        pushq %r14
        pushq %r15
        movq %rsp, (%rdi)
        movq %rsi, %rsp
        popq %r15
        popq %r14
        popq %r13
        popq %r12
        popq %rbx
        popq %rbp
        ret

        .globl fork_trampoline
fork_trampoline:                        /* a new process's first way out */
        movq %rsp, %rdi
        call user_return                /* its tid (CLONE_CHILD_SETTID), signals */
        jmp trap_exit

        .data
        .balign 8
        .globl syscall_kernel_rsp
syscall_kernel_rsp:     .quad 0
syscall_user_rsp:       .quad 0

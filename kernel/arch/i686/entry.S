/*
 * Rainyday i686: kernel entry and exit. As x86-64's: every way into the kernel
 * builds a struct trapframe (trap.h) on the kernel stack, and every way out
 * is trap_exit, which pops it and does iret.
 *
 * KPTI (0163; pti=on, vm.c): a program runs on tables without the kernel but
 * for this file's code and what the CPU reads on its way in (cpu.c's cpu_tables and
 * entry_area). They are the 4 entries after the kernel's own 4, in the same
 * page: so CR3 with bit 5 set is a program's, without it the kernel's,
 * and nothing in memory has to be read to know. The CPU arrives on a small stack of
 * its own (entry_area); the frame is moved to the process's kernel stack once
 * the tables are the kernel's, and back to it on the way out.
 */

#include "asm/layout.h"

#define SYSCALL_VECTOR 0x100
#define TF_EAX  24                      /* struct trapframe */
#define TF_CS   56
#define TF_SS   68
#define TF_SIZE 72
#define CR3_USER 32

        .text
        .balign 4096
        .globl entry_text_start, entry_text_end        /* (KPTI: mapped for a program too) */
entry_text_start:
/* the exceptions, interrupts and messages (0..127): the CPU pushes an error
   code for some only; the others push 0 so the frame is the same shape */
        .set vec, 0
        .rept 128
1:
        .if !(vec == 8 || (vec >= 10 && vec <= 14) || vec == 17 || vec == 21 || vec == 29 || vec == 30)
        pushl $0
        .endif
        pushl $vec
        jmp trap_common
        .pushsection .rodata.isr, "a"
        .long 1b
        .popsection
        .set vec, vec + 1
        .endr
        .pushsection .rodata.isr, "a"
        .globl isr_table                /* (cpu.c fills the IDT from it) */
        .set isr_table, . - 128 * 4
        .popsection

        .macro ENTER
        cld
        pushl %gs
        pushl %fs
        pushl %es
        pushl %ds
        pushl %eax
        pushl %ebp
        pushl %edi
        pushl %esi
        pushl %edx
        pushl %ecx
        pushl %ebx
        movl $KERNEL_DS, %eax
        movw %ax, %ds
        movw %ax, %es
        movl %cr3, %ebx                 /* (kept: a trap in the way out itself needs it, below) */
        testb $CR3_USER, %bl
        jz 8f
        movl %ebx, %eax
        andl $~CR3_USER, %eax
        movl %eax, %cr3
        testb $3, TF_CS(%esp)
        jz 8f                           /* (on the way out: it stays on this stack) */
        movl %esp, %esi
        movl TF_SIZE(%esp), %esp        /* the process's stack: the word above the frame (entry_area) */
        subl $TF_SIZE, %esp
        movl %esp, %edi
        movl $TF_SIZE / 4, %ecx
        rep movsl
8:
        cmpb $0, uaccess_smap           /* AC off: an interrupt does not clear it, and a program may set it */
        je 9f
        clac
9:
        .endm

trap_common:
        ENTER
        pushl %esp
        call trap
        addl $4, %esp
        testb $3, TF_CS(%esp)
        jnz trap_exit
        testb $CR3_USER, %bl
        jz 1f
        movl %ebx, %cr3                 /* back into the way out, on a program's tables */
        jmp 1f

        .globl syscall_int              /* int $0x80 */
syscall_int:
        pushl $0
        pushl $SYSCALL_VECTOR
        ENTER
        pushl %esp
        call syscall_dispatch
        movl %eax, 4 + TF_EAX(%esp)     /* the result */
        leal 4(%esp), %eax
        movl %eax, (%esp)               /* (the frame; an argument is the callee's to change) */
        call user_return                /* preemption, signals */
        addl $4, %esp

trap_exit:
        testb $3, TF_CS(%esp)
        jz 1f
        movl $USER_CS, TF_CS(%esp)      /* (iret must not fault here: no segment of a program's making) */
        movl $USER_DS, TF_SS(%esp)
        call kpti_stack                 /* this CPU's entry stack; 0: no KPTI */
        testl %eax, %eax
        jz 1f
        movl %esp, %esi
        leal -TF_SIZE(%eax), %edi
        movl %edi, %esp
        movl $TF_SIZE / 4, %ecx
        rep movsl
        movl %cr3, %eax
        orl $CR3_USER, %eax
        movl %eax, %cr3
1:      popl %ebx
        popl %ecx
        popl %edx
        popl %esi
        popl %edi
        popl %ebp
        popl %eax
        /* a selector whose descriptor is gone meanwhile (set_thread_area)
           faults: trap() makes it 0 and the pop goes again */
        .globl seg_pops, seg_pop_gs, seg_pops_end
seg_pops:
        popl %ds
        popl %es
        popl %fs
seg_pop_gs:
        popl %gs
seg_pops_end:
        addl $8, %esp                   /* vector, error */
        iret
        .balign 4096
entry_text_end:

/*
 * swtch(uint64_t *save, uint64_t load): save the callee-saved registers on
 * this kernel stack, store its esp in *save, continue on the stack whose esp
 * is load. A new process's stack is made to "return" into fork_trampoline,
 * with its trapframe right above.
 */
        .globl swtch
swtch:
        movl 4(%esp), %eax
        movl 8(%esp), %edx
        pushl %ebp
        pushl %ebx
        pushl %esi
        pushl %edi
        movl %esp, (%eax)
        movl $0, 4(%eax)
        movl %edx, %esp
        popl %edi
        popl %esi
        popl %ebx
        popl %ebp
        ret

        .globl fork_trampoline
fork_trampoline:                        /* a new process's first way out */
        pushl %esp
        call user_return                /* its tid (CLONE_CHILD_SETTID), signals */
        addl $4, %esp
        jmp trap_exit

/* a double fault: a task of its own (cpu.c), so a stack that works */
        .globl double_fault_task
double_fault_task:
        call double_fault
1:      hlt
        jmp 1b

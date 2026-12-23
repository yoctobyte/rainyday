/*
 * Rainyday x86-64: kernel entry and exit.
 *
 * Every way into the kernel (exception, interrupt, syscall) builds a struct
 * trapframe (trap.h) on the kernel stack and every way out is trap_return,
 * which pops it and does iretq. One frame, one exit path.
 */

#include "asm/layout.h"

#define SYSCALL_VECTOR 0x100

/* KPTI (0163). kpti_area: a page per CPU, mapped in every process's user
   page tables too (with the entry code below, the GDT, IDT and IST
   stacks): its first words are the CPU's syscall slots, then its kernel
   CR3, the TSS, and at its end the stack the CPU arrives on from user
   mode (TSS.rsp0). Two flags in CPU 0's page: KPTI on, MDS clearing on.
   A process's page tables are a pair, 8 KiB aligned: the kernel's at X,
   the user's at X + 4096 (bit 12 of CR3 says which is loaded). */
#define KPTI_URSP   0                   /* the user's rsp at SYSCALL */
#define KPTI_KSTACK 8                   /* the current process's kernel stack top */
#define KPTI_KCR3   16                  /* its kernel page tables */
#define KPTI_UCR3   24                  /* its user page tables (the no-flush bit while PCID 2 is good) */
#define KPTI_BOOTCR3 32                 /* (CPU 0's page) the kernel's own tables: bit 12 may be set */
#define KPTI_ON     40                  /* (CPU 0's page) */
#define KPTI_PCID   42                  /* (CPU 0's page) PCID: kernel 1, user 2 */
#define KPTI_MDS    41                  /* (CPU 0's page) */
#define VERW_RSP    .byte 0x0f, 0x00, 0x2c, 0x24    /* verw (%rsp) */
#define STR_EAX     .byte 0x0f, 0x00, 0xc8          /* str %eax: TSS_SEL + 16 * cpu */

        /* MDS/TAA (0163, cpu.c's cpu_mds_clear): VERW with a memory operand
   clears the CPU's buffers; the last thing before going back to user
   mode, the registers already the user's. Its operand is a data selector
   put in the frame's vector slot at 0(%rsp), no longer needed. (VERW by
   bytes: 0f 00 /5, verw (%rsp), as pxx's assembler has no mnemonic.) The
   flags it changes are the kernel's: SYSRET takes r11, IRETQ the frame. */
.macro MDS_CLEAR
        cmpb $0, kpti_area+KPTI_MDS(%rip)
        je 9f
        movq $KERNEL_DS, (%rsp)
        .byte 0x0f, 0x00, 0x2c, 0x24    /* verw (%rsp) */
9:
.endm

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
        .globl entry_text_start
entry_text_start:                       /* (KPTI: mapped for user mode, to entry_text_end) */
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
        /* message-signalled interrupts (MSI) of PCI devices: 64..127 */
        ISR_NOERR 64
        ISR_NOERR 65
        ISR_NOERR 66
        ISR_NOERR 67
        ISR_NOERR 68
        ISR_NOERR 69
        ISR_NOERR 70
        ISR_NOERR 71
        ISR_NOERR 72
        ISR_NOERR 73
        ISR_NOERR 74
        ISR_NOERR 75
        ISR_NOERR 76
        ISR_NOERR 77
        ISR_NOERR 78
        ISR_NOERR 79
        ISR_NOERR 80
        ISR_NOERR 81
        ISR_NOERR 82
        ISR_NOERR 83
        ISR_NOERR 84
        ISR_NOERR 85
        ISR_NOERR 86
        ISR_NOERR 87
        ISR_NOERR 88
        ISR_NOERR 89
        ISR_NOERR 90
        ISR_NOERR 91
        ISR_NOERR 92
        ISR_NOERR 93
        ISR_NOERR 94
        ISR_NOERR 95
        ISR_NOERR 96
        ISR_NOERR 97
        ISR_NOERR 98
        ISR_NOERR 99
        ISR_NOERR 100
        ISR_NOERR 101
        ISR_NOERR 102
        ISR_NOERR 103
        ISR_NOERR 104
        ISR_NOERR 105
        ISR_NOERR 106
        ISR_NOERR 107
        ISR_NOERR 108
        ISR_NOERR 109
        ISR_NOERR 110
        ISR_NOERR 111
        ISR_NOERR 112
        ISR_NOERR 113
        ISR_NOERR 114
        ISR_NOERR 115
        ISR_NOERR 116
        ISR_NOERR 117
        ISR_NOERR 118
        ISR_NOERR 119
        ISR_NOERR 120
        ISR_NOERR 121
        ISR_NOERR 122
        ISR_NOERR 123
        ISR_NOERR 124
        ISR_NOERR 125
        ISR_NOERR 126
        ISR_NOERR 127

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
        .quad isr64, isr65, isr66, isr67, isr68, isr69, isr70, isr71
        .quad isr72, isr73, isr74, isr75, isr76, isr77, isr78, isr79
        .quad isr80, isr81, isr82, isr83, isr84, isr85, isr86, isr87
        .quad isr88, isr89, isr90, isr91, isr92, isr93, isr94, isr95
        .quad isr96, isr97, isr98, isr99, isr100, isr101, isr102, isr103
        .quad isr104, isr105, isr106, isr107, isr108, isr109, isr110, isr111
        .quad isr112, isr113, isr114, isr115, isr116, isr117, isr118, isr119
        .quad isr120, isr121, isr122, isr123, isr124, isr125, isr126, isr127

        .text
trap_common:
        cld
        cmpb $0, kpti_area+KPTI_ON(%rip)
        je 3f
        testb $3, 3*8(%rsp)             /* from user mode (cs) */
        jz 2f
        cmpq $2, (%rsp)                 /* NMI, #DF, #MC: on an IST stack, not the entry stack */
        je 2f
        cmpq $8, (%rsp)
        je 2f
        cmpq $18, (%rsp)
        je 2f
        /* from user mode: on this CPU's entry stack, the user's page tables.
           The kernel's, then the frame (rbx rax vector error rip cs rflags
           rsp ss) onto the process's kernel stack */
        pushq %rax
        pushq %rbx
        movq %rsp, %rbx
        andq $-4096, %rbx               /* this CPU's kpti_area page */
        movq KPTI_KCR3(%rbx), %rax
        movq %rax, %cr3
        movq KPTI_KSTACK(%rbx), %rax
        subq $72, %rax
        movq 0(%rsp), %rbx
        movq %rbx, 0(%rax)
        movq 8(%rsp), %rbx
        movq %rbx, 8(%rax)
        movq 16(%rsp), %rbx
        movq %rbx, 16(%rax)
        movq 24(%rsp), %rbx
        movq %rbx, 24(%rax)
        movq 32(%rsp), %rbx
        movq %rbx, 32(%rax)
        movq 40(%rsp), %rbx
        movq %rbx, 40(%rax)
        movq 48(%rsp), %rbx
        movq %rbx, 48(%rax)
        movq 56(%rsp), %rbx
        movq %rbx, 56(%rax)
        movq 64(%rsp), %rbx
        movq %rbx, 64(%rax)
        movq %rax, %rsp
        popq %rbx
        popq %rax
        jmp 3f
2:      /* kernel mode, or an IST vector: the user's tables are loaded only
           between the exit's switch and its iretq/sysret, where just an
           NMI, #DF or #MC can come. The kernel's again; an NMI that goes
           back (S3's parking) puts the user's back: kept in its error slot */
        pushq %rax
        movq %cr3, %rax
        testq $0x1000, %rax
        jz 1f
        pushq %rbx                      /* (boot_pml4 is anywhere: not the user's) */
        movq %rax, %rbx
        andq $-4096, %rbx
        cmpq kpti_area+KPTI_BOOTCR3(%rip), %rbx
        popq %rbx
        je 1f
        cmpq $2, 8(%rsp)
        jne 4f
        movq %rax, 16(%rsp)             /* (NMI's error slot: 0 otherwise) */
4:
        andq $-8192, %rax               /* the kernel's tables: X, PCID 1 or none */
        cmpb $0, kpti_area+KPTI_PCID(%rip)
        je 6f
        orq $1, %rax
6:
        movq %rax, %cr3
1:
        popq %rax
3:
        /* AC off (SMAP on again): an interrupt or exception does not clear
           it, and a program may set it. The iretq back puts back whatever
           was interrupted, a copy in uaccess.S with AC on included. */
        cmpb $0, uaccess_smap(%rip)
        je 1f
        clac
1:
        PUSH_REGS
        movq %rsp, %rdi
        call trap
        jmp trap_exit

/*
 * SYSCALL: the CPU put the user RIP in RCX and RFLAGS in R11, masked IF
 * (MSR_FMASK), and left RSP on the user stack. Each CPU enters at its own
 * copy of the first lines (MSR_LSTAR), with its own two scratch words:
 * syscall_slots[cpu] = { user rsp, kernel rsp }. Arguments: RDI RSI RDX
 * R10 R8 R9, number in RAX, result back in RAX.
 */
        .macro SYSCALL_ENTRY n
        .globl syscall_entry\n
syscall_entry\n:
        movq %rsp, kpti_area+4096*\n+KPTI_URSP(%rip)
        cmpb $0, kpti_area+KPTI_ON(%rip)
        je 1f
        movq kpti_area+4096*\n+KPTI_KCR3(%rip), %rsp
        movq %rsp, %cr3                 /* KPTI: the kernel's tables (rsp as scratch) */
1:
        movq kpti_area+4096*\n+KPTI_KSTACK(%rip), %rsp
        pushq $USER_DS                  /* ss */
        pushq kpti_area+4096*\n+KPTI_URSP(%rip)        /* rsp */
        jmp syscall_common
        .endm

        SYSCALL_ENTRY 0
        SYSCALL_ENTRY 1
        SYSCALL_ENTRY 2
        SYSCALL_ENTRY 3
        SYSCALL_ENTRY 4
        SYSCALL_ENTRY 5
        SYSCALL_ENTRY 6
        SYSCALL_ENTRY 7
        SYSCALL_ENTRY 8
        SYSCALL_ENTRY 9
        SYSCALL_ENTRY 10
        SYSCALL_ENTRY 11
        SYSCALL_ENTRY 12
        SYSCALL_ENTRY 13
        SYSCALL_ENTRY 14
        SYSCALL_ENTRY 15

syscall_common:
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
        /* back by SYSRET when the frame is what SYSCALL left (rcx the rip,
           r11 the flags, the user segments, no RF or TF, a canonical rip
           below 2^47: Intel's SYSRET faults in ring 0 otherwise); a frame
           a signal, ptrace or NOT changed goes by IRETQ. SYSRET is the
           cheaper by a few hundred cycles (ticket 0157). */
        movq 17*8(%rsp), %rcx           /* rip */
        cmpq %rcx, 12*8(%rsp)
        jne trap_exit
        movq 19*8(%rsp), %r11           /* rflags */
        cmpq %r11, 4*8(%rsp)
        jne trap_exit
        testq $0x10100, %r11            /* RF, TF */
        jnz trap_exit
        cmpq $USER_CS, 18*8(%rsp)
        jne trap_exit
        cmpq $USER_DS, 21*8(%rsp)
        jne trap_exit
        shrq $47, %rcx
        jnz trap_exit
        POP_REGS                        /* (rcx the rip, r11 the flags again) */
        cmpb $0, kpti_area+KPTI_ON(%rip)
        jne kpti_sysret
        MDS_CLEAR                       /* (the frame's vector slot its operand) */
        movq 5*8(%rsp), %rsp            /* past vector, error, rip, cs, rflags: the user's rsp */
        sysretq

/* KPTI's ways out: rax and rbx kept, the rest of the way on this CPU's
   entry stack (the TR selector says which CPU), then the user's tables,
   the buffers cleared (MDS), the registers back. Stack here: rbx rax
   vector error rip cs rflags rsp ss. */
kpti_sysret:
        pushq %rax
        pushq %rbx
        STR_EAX
        subl $TSS_SEL, %eax
        shll $8, %eax                   /* 4096 * cpu */
        leaq kpti_area+4096-32(%rip), %rbx
        addq %rbx, %rax                 /* there: VERW's selector, rbx, rax, the user's rsp */
        movq $KERNEL_DS, 0(%rax)
        movq 0(%rsp), %rbx
        movq %rbx, 8(%rax)
        movq 8(%rsp), %rbx
        movq %rbx, 16(%rax)
        movq 56(%rsp), %rbx
        movq %rbx, 24(%rax)
        movq %rax, %rsp
        andq $-4096, %rax               /* this CPU's kpti_area page */
        movq KPTI_UCR3(%rax), %rbx
        movq %rbx, %cr3
        cmpb $0, kpti_area+KPTI_PCID(%rip)
        je 5f
        btsq $63, KPTI_UCR3(%rax)       /* (PCID 2's entries good from here) */
5:
        cmpb $0, kpti_area+KPTI_MDS(%rip)
        je 1f
        VERW_RSP
1:
        addq $8, %rsp
        popq %rbx
        popq %rax
        popq %rsp
        sysretq

kpti_iret:
        pushq %rax
        pushq %rbx
        STR_EAX
        subl $TSS_SEL, %eax
        shll $8, %eax
        leaq kpti_area+4096-64(%rip), %rbx
        addq %rbx, %rax                 /* there: the selector, rbx, rax, rip cs rflags rsp ss */
        movq $KERNEL_DS, 0(%rax)
        movq 0(%rsp), %rbx
        movq %rbx, 8(%rax)
        movq 8(%rsp), %rbx
        movq %rbx, 16(%rax)
        movq 32(%rsp), %rbx
        movq %rbx, 24(%rax)
        movq 40(%rsp), %rbx
        movq %rbx, 32(%rax)
        movq 48(%rsp), %rbx
        movq %rbx, 40(%rax)
        movq 56(%rsp), %rbx
        movq %rbx, 48(%rax)
        movq 64(%rsp), %rbx
        movq %rbx, 56(%rax)
        movq %rax, %rsp
        andq $-4096, %rax               /* this CPU's kpti_area page */
        movq KPTI_UCR3(%rax), %rbx
        movq %rbx, %cr3
        cmpb $0, kpti_area+KPTI_PCID(%rip)
        je 5f
        btsq $63, KPTI_UCR3(%rax)       /* (PCID 2's entries good from here) */
5:
        cmpb $0, kpti_area+KPTI_MDS(%rip)
        je 1f
        VERW_RSP
1:
        addq $8, %rsp
        popq %rbx
        popq %rax
        iretq

        .globl trap_return
trap_return:                            /* (struct trapframe *tf) */
        movq %rdi, %rsp
trap_exit:
        POP_REGS
        testb $3, 3*8(%rsp)             /* to user mode (the frame's cs) */
        jz 1f
        cmpb $0, kpti_area+KPTI_ON(%rip)
        jne kpti_iret
        MDS_CLEAR
        jmp 2f
1:      /* to kernel mode: an NMI that found the user's tables puts them back */
        cmpq $2, (%rsp)
        jne 2f
        cmpq $0, 8(%rsp)
        je 2f
        pushq %rax
        movq 16(%rsp), %rax
        movq %rax, %cr3
        popq %rax
2:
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

/* SYSCALL from 32-bit code (compatibility mode: a far jump to USER32_CS):
   no such calls here (32-bit programs use int $0x80), so -ENOSYS and back,
   touching nothing, as Linux's entry_SYSCALL32_ignore. MSR_CSTAR had been
   left 0: on AMD the CPU entered ring 0 there, on the user's stack (the
   second audit's H1). Interrupts are off (FMASK); NMI, #DF and #MC have
   their own stacks. */
        .globl syscall32_ignore
syscall32_ignore:
        movl $-38, %eax                 /* -ENOSYS */
        .byte 0x0f, 0x07                /* sysretl: to RCX, flags from R11, 32-bit */

        .globl entry_text_end
entry_text_end:

        .section .rodata
        .balign 8
        .globl syscall_entries
syscall_entries:
        .quad syscall_entry0, syscall_entry1, syscall_entry2, syscall_entry3
        .quad syscall_entry4, syscall_entry5, syscall_entry6, syscall_entry7
        .quad syscall_entry8, syscall_entry9, syscall_entry10, syscall_entry11
        .quad syscall_entry12, syscall_entry13, syscall_entry14, syscall_entry15

        .bss
        .balign 4096
        .globl kpti_area
kpti_area:              .skip 4096 * 16         /* MAXCPU pages (cpu.c, vm.c) */

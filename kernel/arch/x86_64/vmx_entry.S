/* Rainyday x86-64: into a guest and back (VT-x; kvm.c, ticket 0166).

   int vmx_run(struct vmx_gprs *g, int launched)
     g: the guest's general registers (rax..r15 but rsp, which is the
     VMCS's) and cr2, loaded before the entry and stored at the exit;
     launched: 0 VMLAUNCH (the VMCS's first entry on this CPU), else
     VMRESUME. Returns 0 after a VM exit, 1 when the entry itself failed
     (VMfailInvalid or VMfailValid: the VMCS's instruction error says why).

   The VMCS's HOST_RIP is vmx_exit_point; HOST_RSP is written here, each
   entry, as the stack at this point (the callee-saved registers and g
   pushed). The exit loads the host's CR3, segments, GDTR/IDTR bases,
   EFER and PAT from the VMCS; the general registers are the guest's,
   saved here first. Interrupts are off throughout (the caller's), and
   VM exits leave them off.

   VMX instructions as bytes: not every assembler that builds this file
   knows them (pxx's). vmwrite %rsp to field %rax: 0f 79 c4; vmlaunch:
   0f 01 c2; vmresume: 0f 01 c3. */

    .text
    .globl vmx_run
    .globl vmx_exit_point

/* struct vmx_gprs: rax 0, rbx 8, rcx 16, rdx 24, rsi 32, rdi 40, rbp 48,
   r8 56 .. r15 112, cr2 120 */
vmx_run:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rdi                      /* g, found again at the exit */
    movq $0x6C14, %rax              /* HOST_RSP */
    .byte 0x0f, 0x79, 0xc4          /* vmwrite %rsp, field %rax */
    movq 120(%rdi), %rax
    movq %rax, %cr2
    /* MDS/TAA (0163): the CPU's buffers cleared before the guest runs, as
       on the way back to user mode (entry.S's MDS_CLEAR); before the cmpl,
       whose flags the jne below needs */
    cmpb $0, kpti_area+41(%rip)       /* (KPTI_MDS: entry.S) */
    je 3f
    pushq $0x18                     /* KERNEL_DS: VERW's operand */
    .byte 0x0f, 0x00, 0x2c, 0x24    /* verw (%rsp) */
    addq $8, %rsp
3:
    cmpl $0, %esi                   /* (the flags survive the moves below) */
    movq 0(%rdi), %rax
    movq 8(%rdi), %rbx
    movq 16(%rdi), %rcx
    movq 24(%rdi), %rdx
    movq 32(%rdi), %rsi
    movq 48(%rdi), %rbp
    movq 56(%rdi), %r8
    movq 64(%rdi), %r9
    movq 72(%rdi), %r10
    movq 80(%rdi), %r11
    movq 88(%rdi), %r12
    movq 96(%rdi), %r13
    movq 104(%rdi), %r14
    movq 112(%rdi), %r15
    movq 40(%rdi), %rdi
    jne 1f
    .byte 0x0f, 0x01, 0xc2          /* vmlaunch */
    jmp 2f
1:  .byte 0x0f, 0x01, 0xc3          /* vmresume */
2:  /* the entry failed: still here, the guest's registers in ours */
    popq %rdi
    movl $1, %eax
    jmp 3f

vmx_exit_point:
    pushq %rdi                      /* the guest's */
    movq 8(%rsp), %rdi              /* g */
    movq %rax, 0(%rdi)
    movq %rbx, 8(%rdi)
    movq %rcx, 16(%rdi)
    movq %rdx, 24(%rdi)
    movq %rsi, 32(%rdi)
    movq %rbp, 48(%rdi)
    movq %r8, 56(%rdi)
    movq %r9, 64(%rdi)
    movq %r10, 72(%rdi)
    movq %r11, 80(%rdi)
    movq %r12, 88(%rdi)
    movq %r13, 96(%rdi)
    movq %r14, 104(%rdi)
    movq %r15, 112(%rdi)
    popq %rax
    movq %rax, 40(%rdi)
    movq %cr2, %rax
    movq %rax, 120(%rdi)
    popq %rdi                       /* (g again) */
    xorl %eax, %eax
3:  popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret

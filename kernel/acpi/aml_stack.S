/* Rainyday: the AML interpreter's own stack (acpi/aml.c, 0067).
   long aml_on_stack(void *top, long (*fn)(void *), void *arg): fn(arg) with
   the stack pointer at top, 16-aligned (call leaves it as the ABI wants at
   fn's entry); rbx, callee-saved, keeps the old one. */
#if defined(__x86_64__)
    .text
    .globl aml_on_stack
    .type aml_on_stack, @function
aml_on_stack:
    push %rbx
    mov %rsp, %rbx
    mov %rdi, %rsp
    mov %rdx, %rdi
    call *%rsi
    mov %rbx, %rsp
    pop %rbx
    ret
    .size aml_on_stack, . - aml_on_stack
#elif defined(__i386__)                 /* (the arguments on the caller's stack; ebx callee-saved) */
    .text
    .globl aml_on_stack
    .type aml_on_stack, @function
aml_on_stack:
    push %ebx
    mov %esp, %ebx
    mov 16(%ebx), %eax
    mov 12(%ebx), %edx
    mov 8(%ebx), %esp
    push %eax
    call *%edx
    mov %ebx, %esp
    pop %ebx
    ret
    .size aml_on_stack, . - aml_on_stack
#elif defined(__aarch64__)
    .text
    .globl aml_on_stack
aml_on_stack:
    stp x29, x30, [sp, #-32]!
    str x19, [sp, #16]
    mov x29, sp
    mov x19, sp
    mov sp, x0
    mov x0, x2
    blr x1
    mov sp, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
#endif
    .section .note.GNU-stack, "", @progbits

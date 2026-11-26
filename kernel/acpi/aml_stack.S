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
#endif
    .section .note.GNU-stack, "", @progbits

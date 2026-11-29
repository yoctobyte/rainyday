/*
 * Rainyday x86-64: S3's context (suspend.c). suspend_save keeps the
 * callee-saved registers, the stack and where it returns to, and returns
 * 0; suspend_jump, after the wake, puts them back and returns from that
 * suspend_save a second time, with 1.
 */
        .text
        .globl suspend_save
suspend_save:
        movq %rbx, 0(%rdi)
        movq %rbp, 8(%rdi)
        movq %r12, 16(%rdi)
        movq %r13, 24(%rdi)
        movq %r14, 32(%rdi)
        movq %r15, 40(%rdi)
        leaq 8(%rsp), %rax
        movq %rax, 48(%rdi)
        movq (%rsp), %rax
        movq %rax, 56(%rdi)
        xorl %eax, %eax
        ret

        .globl suspend_jump
suspend_jump:
        movq 0(%rdi), %rbx
        movq 8(%rdi), %rbp
        movq 16(%rdi), %r12
        movq 24(%rdi), %r13
        movq 32(%rdi), %r14
        movq 40(%rdi), %r15
        movq 48(%rdi), %rsp
        movq 56(%rdi), %rcx
        movl $1, %eax
        jmp *%rcx

/*
 * Hibernation's last step (ticket 0067), copied to a frame of its own and
 * run there through the direct map: page tables made for it (rdi, their
 * physical address: the direct map, the kernel's mapping, the first GiBs
 * at 0), then each page of the image that had to wait (its place was the
 * booting kernel's) copied over it, from the list at rsi (direct-map
 * addresses: a node is [next, count, then count pairs of dst, src]),
 * then the stack at rcx and a jump to rdx (the image's s3 wake path).
 * Position independent; nothing of the kernel's touched while it copies.
 */
        .globl hib_stub, hib_stub_end
hib_stub:
        movq %rcx, %r12
        movq %rdx, %r13
        movq %rdi, %cr3
        movq %rsi, %r11
1:      testq %r11, %r11
        jz 3f
        movq 8(%r11), %r8
        leaq 16(%r11), %r9
2:      testq %r8, %r8
        jz 4f
        movq (%r9), %rdi
        movq 8(%r9), %rsi
        movl $512, %ecx
        cld
        rep movsq
        addq $16, %r9
        decq %r8
        jmp 2b
4:      movq (%r11), %r11
        jmp 1b
3:      movq %r12, %rsp
        jmp *%r13
hib_stub_end:

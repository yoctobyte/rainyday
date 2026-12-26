/*
 * Rainyday i686: a sleep's context and a hibernation's last step, as
 * arch/x86_64/s3ctx.S has them. suspend_save returns 0, and by suspend_jump
 * once more, with 1.
 */
        .text
        .globl suspend_save, suspend_jump
suspend_save:
        movl 4(%esp), %eax
        movl %ebx, 0(%eax)
        movl %esi, 4(%eax)
        movl %edi, 8(%eax)
        movl %ebp, 12(%eax)
        leal 4(%esp), %ecx
        movl %ecx, 16(%eax)
        movl (%esp), %ecx
        movl %ecx, 20(%eax)
        xorl %eax, %eax
        ret

suspend_jump:
        movl 4(%esp), %edx
        movl 0(%edx), %ebx
        movl 4(%edx), %esi
        movl 8(%edx), %edi
        movl 12(%edx), %ebp
        movl 16(%edx), %esp
        movl 20(%edx), %ecx
        movl $1, %eax
        jmp *%ecx

/*
 * hib_stub(tables, list, where to, stack), each 64 bits on the stack; run in
 * a frame of its own through the direct map. The pairs of a node are taken
 * from the last on: the i-th ends 16 + 16 * i bytes into it.
 */
        .globl hib_stub, hib_stub_end
hib_stub:
        cld
        movl 4(%esp), %eax
        movl 12(%esp), %ebp             /* the node */
        movl 20(%esp), %ebx
        movl 28(%esp), %edx
        movl %eax, %cr3
1:      testl %ebp, %ebp
        jz 3f
        movl 8(%ebp), %eax              /* how many pairs */
2:      testl %eax, %eax
        jz 4f
        movl %eax, %ecx
        shll $4, %ecx
        movl (%ebp,%ecx), %edi
        movl 8(%ebp,%ecx), %esi
        movl $1024, %ecx
        rep movsl
        decl %eax
        jmp 2b
4:      movl (%ebp), %ebp
        jmp 1b
3:      movl %edx, %esp
        pushl $0                        /* (as if called) */
        jmp *%ebx
hib_stub_end:

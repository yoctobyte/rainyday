/* Rainyday x86-64: memcpy and memset (tickets 0060, 0164). Up to 128
 * bytes by words, the last ones overlapping. More: with the CPU's string
 * instructions, by bytes where it has fast ones (ERMS, Ivy Bridge and
 * later: mem_erms, cpu.c), else by words, the destination aligned: there
 * rep movsb took 1.1 ns a byte when the two ends were not aligned alike,
 * as a packet's seldom are (a Xeon E5645: 32 KiB in 36 us, now 4.5 to 6.5).
 * The direction flag is clear: every way into the kernel clears it
 * (entry.S), and nothing sets it. uaccess.S has the same copy for user
 * memory. */
    .text
    .globl memcpy, memset, mem_erms

/* void *memcpy(void *dst, const void *src, size_t n) */
memcpy:
    movq %rdi, %rax
    cmpq $16, %rdx
    ja 3f
    cmpl $8, %edx
    jb 1f
    movq (%rsi), %rcx
    movq -8(%rsi,%rdx), %r8
    movq %rcx, (%rdi)
    movq %r8, -8(%rdi,%rdx)
    ret
1:  cmpl $4, %edx
    jb 2f
    movl (%rsi), %ecx
    movl -4(%rsi,%rdx), %r8d
    movl %ecx, (%rdi)
    movl %r8d, -4(%rdi,%rdx)
    ret
2:  testl %edx, %edx
    jz 9f
    movzbl (%rsi), %ecx                 /* (1 to 3: the first, the middle, the last) */
    movzbl -1(%rsi,%rdx), %r8d
    movq %rdx, %r9
    shrq $1, %r9
    movzbl (%rsi,%r9), %r10d
    movb %cl, (%rdi)
    movb %r10b, (%rdi,%r9)
    movb %r8b, -1(%rdi,%rdx)
9:  ret
3:  cmpq $128, %rdx
    ja 5f
    movq -16(%rsi,%rdx), %r8
    movq -8(%rsi,%rdx), %r9
    leaq -16(%rdi,%rdx), %r10
4:  movq (%rsi), %rcx
    movq 8(%rsi), %r11
    movq %rcx, (%rdi)
    movq %r11, 8(%rdi)
    addq $16, %rsi
    addq $16, %rdi
    subq $16, %rdx
    cmpq $16, %rdx
    ja 4b
    movq %r8, (%r10)
    movq %r9, 8(%r10)
    ret
5:  cmpb $0, mem_erms(%rip)
    je 6f
    movq %rdx, %rcx
    rep movsb
    ret
6:  movq (%rsi), %r9                    /* the first 8 and the last 8 apart: words between, dst aligned */
    movq -8(%rsi,%rdx), %r8
    leaq -8(%rdi,%rdx), %r10
    movq %r9, (%rdi)
    movl %edi, %ecx
    andl $7, %ecx
    subq $8, %rcx                       /* (minus the 1 to 8 bytes that aligns it by) */
    subq %rcx, %rdi
    subq %rcx, %rsi
    addq %rdx, %rcx
    shrq $3, %rcx
    rep movsq
    movq %r8, (%r10)
    ret

/* void *memset(void *dst, int c, size_t n) */
memset:
    movq %rdi, %r9
    movzbl %sil, %eax
    movabsq $0x0101010101010101, %rcx
    imulq %rcx, %rax
    cmpq $8, %rdx
    jb 3f
    leaq -8(%rdi,%rdx), %r10
    cmpq $128, %rdx
    ja 5f
2:  movq %rax, (%rdi)
    addq $8, %rdi
    cmpq %r10, %rdi
    jb 2b
    movq %rax, (%r10)
    movq %r9, %rax
    ret
3:  testl %edx, %edx
    jz 9f
4:  movb %al, -1(%rdi,%rdx)
    subl $1, %edx
    jnz 4b
9:  movq %r9, %rax
    ret
5:  cmpb $0, mem_erms(%rip)
    je 6f
    movq %rdx, %rcx
    rep stosb
    movq %r9, %rax
    ret
6:  movq %rax, (%rdi)
    movq %rax, (%r10)
    movl %edi, %ecx
    andl $7, %ecx
    subq $8, %rcx
    subq %rcx, %rdi
    addq %rdx, %rcx
    shrq $3, %rcx
    rep stosq
    movq %r9, %rax
    ret

    .data
mem_erms:                               /* 1: rep movsb is fast here */
    .byte 0

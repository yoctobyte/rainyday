/* Rainyday x86-64: memcpy and memset with the CPU's string instructions
 * (ticket 0060): rep movsb and rep stosb, as Linux's on a CPU with fast
 * strings (ERMS: Ivy Bridge and later; correct, only slower, on older
 * ones). They took a third of the time of the portable word loops
 * (lib/memcpy.c) for 64 KiB. The direction flag is clear: every way into
 * the kernel clears it (entry.S), and nothing sets it. */
    .text
    .globl memcpy, memset

/* void *memcpy(void *dst, const void *src, size_t n) */
memcpy:
    movq %rdi, %rax
    movq %rdx, %rcx
    rep movsb
    ret

/* void *memset(void *dst, int c, size_t n) */
memset:
    movq %rdi, %r9
    movl %esi, %eax
    movq %rdx, %rcx
    rep stosb
    movq %r9, %rax
    ret

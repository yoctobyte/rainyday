/* Rainyday x86-64: crc32c with the CPU's crc32 instruction (SSE4.2; it works
 * on general registers, not the SSE ones the kernel leaves alone), 8 bytes
 * a step. Only called when CPUID says the CPU has it (cpu_crc32c, cpu.c).
 * Encoded by hand, for every assembler: crc32q (%rsi),%rax and
 * crc32b (%rsi),%eax. Without the final inversion, as lib/crc32c.c. */
    .text
    .globl crc32c_hw
/* uint32_t crc32c_hw(uint32_t crc, const void *p, size_t n) */
crc32c_hw:
    movl %edi, %eax
1:  cmpq $8, %rdx
    jb 2f
    .byte 0xf2, 0x48, 0x0f, 0x38, 0xf1, 0x06    /* crc32q (%rsi), %rax */
    addq $8, %rsi
    subq $8, %rdx
    jmp 1b
2:  testq %rdx, %rdx
    jz 3f
    .byte 0xf2, 0x0f, 0x38, 0xf0, 0x06          /* crc32b (%rsi), %eax */
    incq %rsi
    decq %rdx
    jmp 2b
3:  ret

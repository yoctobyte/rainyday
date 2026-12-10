/* Rainyday x86-64: the vDSO's code (ticket 0096). It is never run in the
 * kernel: vdso.c copies the bytes from vdso_code_start to vdso_code_end into
 * the vDSO's page and builds the ELF around them. So the code is
 * position-independent. It finds the vvar page as the page before its own,
 * and makes no call outside itself.
 *
 * The vvar page (vdso.h's struct vvar, by offset):
 *    0 seq (odd while the kernel writes)   4 mode (0: use the system call)
 *    8 tsc_base   16 tsc_hz (0: ticks only)   24 epoch_sec   32 epoch_ns
 *   40 ticks      48 tick_ns
 * The arithmetic is clock_ns()'s and now_host()'s (tsc.c, syscall.c), step
 * by step, so a read here and a system call agree to the nanosecond.
 * Instructions an assembler may not know are given as bytes. */
    .text
    .balign 16
    .globl vdso_code_start, vdso_code_end
    .globl vdso_clock_gettime, vdso_gettimeofday, vdso_time
vdso_code_start:

/* in: %ecx: 1 a coarse clock, 2 one since 1970. out: %rax nanoseconds
   (since boot, plus epoch_ns for one since 1970), %rdx seconds to add;
   carry set: no fast way, use the system call. %rdi, %rsi are kept. */
vread:
    pushq %rbx
    leaq vdso_code_start(%rip), %r8
    andq $-4096, %r8
    subq $4096, %r8                     /* the vvar page */
1:  movl (%r8), %r9d
    testl $1, %r9d
    jnz 7f
    cmpl $0, 4(%r8)
    je 8f
    movq 16(%r8), %r10
    testl $1, %ecx
    jnz 2f
    testq %r10, %r10
    jz 2f
    .byte 0x0f, 0xae, 0xe8              /* lfence */
    .byte 0x0f, 0x31                    /* rdtsc */
    shlq $32, %rdx
    orq %rdx, %rax
    subq 8(%r8), %rax                   /* d */
    xorl %edx, %edx
    divq %r10                           /* sec = d / hz, rem = d % hz */
    imulq $1000000000, %rax, %rbx
    movq %rdx, %rax
    movl $1000000000, %r11d
    mulq %r11
    divq %r10                           /* rem * 1e9 / hz */
    addq %rbx, %rax
    jmp 3f
2:  movq 40(%r8), %rax                  /* ticks * tick_ns */
    imulq 48(%r8), %rax
3:  xorl %edx, %edx
    testl $2, %ecx
    jz 4f
    addq 32(%r8), %rax
    movq 24(%r8), %rdx
4:  cmpl (%r8), %r9d
    jne 1b                              /* (the kernel wrote meanwhile) */
    popq %rbx
    clc
    ret
7:  .byte 0xf3, 0x90                    /* pause */
    jmp 1b
8:  popq %rbx
    stc
    ret

/* %rax nanoseconds, %rdx seconds to add: %rax seconds, %rdx nanoseconds */
split:
    movq %rdx, %r9
    xorl %edx, %edx
    movl $1000000000, %ecx
    divq %rcx
    addq %r9, %rax
    ret

/* int clock_gettime(clockid_t, struct timespec *): REALTIME 0, MONOTONIC 1,
   MONOTONIC_RAW 4, the COARSE ones 5 and 6, BOOTTIME 7, the ALARM ones 8
   and 9, TAI 11 here; the CPU clocks and the rest by the system call */
vdso_clock_gettime:
    cmpl $11, %edi
    ja 9f
    movl $0xbf3, %eax
    btl %edi, %eax
    jnc 9f
    xorl %ecx, %ecx
    movl $0x60, %eax
    btl %edi, %eax
    jnc 1f
    orl $1, %ecx
1:  movl $0x921, %eax
    btl %edi, %eax
    jnc 2f
    orl $2, %ecx
2:  call vread
    jc 9f
    call split
    movq %rax, (%rsi)
    movq %rdx, 8(%rsi)
    xorl %eax, %eax
    ret
9:  movl $228, %eax                     /* __NR_clock_gettime */
    syscall
    ret

/* int gettimeofday(struct timeval *, struct timezone *) */
vdso_gettimeofday:
    testq %rdi, %rdi
    jz 1f
    movl $2, %ecx
    call vread
    jc 9f
    call split
    movq %rax, (%rdi)
    movq %rdx, %rax
    xorl %edx, %edx
    movl $1000, %ecx
    divq %rcx
    movq %rax, 8(%rdi)
1:  testq %rsi, %rsi
    jz 2f
    movq $0, (%rsi)
2:  xorl %eax, %eax
    ret
9:  movl $96, %eax                      /* __NR_gettimeofday */
    syscall
    ret

/* time_t time(time_t *) */
vdso_time:
    movl $2, %ecx
    call vread
    jc 9f
    call split
    testq %rdi, %rdi
    jz 1f
    movq %rax, (%rdi)
1:  ret
9:  movl $201, %eax                     /* __NR_time */
    syscall
    ret
vdso_code_end:

/* Rainyday x86-64: the kernel's reads and writes of user memory (ticket
 * 0024). A page fault in [uaccess_start, uaccess_fault) that uvm_fault
 * cannot satisfy (no region there, or not one the access may make) resumes
 * at uaccess_fault (trap(), cpu.c), which returns -EFAULT from the function
 * that faulted: so these push nothing, and its ret goes back to their
 * caller. No exception table: the range is the table, the same for both
 * toolchains. The C side (uaccess.c) has checked that the user addresses
 * are below USER_TOP. With SMAP on (uaccess_smap: ticket 0030) stac and
 * clac open user memory around each access. */
    .text
    .globl uaccess_start, uaccess_fault, uaccess_end, uaccess_smap
    .globl copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
    .globl get_user_u32_raw, cmpxchg_user_u32_raw

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n),
   long copy_to_user_raw(void *dst, const void *src, uint64_t n):
   0, or -EFAULT */
copy_from_user_raw:
copy_to_user_raw:
    mov %rdx, %rcx
    cmpb $0, uaccess_smap(%rip)
    je 1f
    stac
1:  cmp $16, %rdx                       /* (as memcpy.S does it) */
    ja 14f
    cmp $8, %edx
    jb 12f
    mov (%rsi), %rcx
    mov -8(%rsi,%rdx), %r8
    mov %rcx, (%rdi)
    mov %r8, -8(%rdi,%rdx)
    jmp 19f
12: cmp $4, %edx
    jb 13f
    mov (%rsi), %ecx
    mov -4(%rsi,%rdx), %r8d
    mov %ecx, (%rdi)
    mov %r8d, -4(%rdi,%rdx)
    jmp 19f
13: rep movsb
    jmp 19f
14: cmp $128, %rdx
    ja 16f
    mov -16(%rsi,%rdx), %r8
    mov -8(%rsi,%rdx), %r9
    lea -16(%rdi,%rdx), %r10
15: mov (%rsi), %rcx
    mov 8(%rsi), %r11
    mov %rcx, (%rdi)
    mov %r11, 8(%rdi)
    add $16, %rsi
    add $16, %rdi
    sub $16, %rdx
    cmp $16, %rdx
    ja 15b
    mov %r8, (%r10)
    mov %r9, 8(%r10)
    jmp 19f
16: cmpb $0, mem_erms(%rip)
    je 17f
    rep movsb
    jmp 19f
17: mov (%rsi), %r9
    mov -8(%rsi,%rdx), %r8
    lea -8(%rdi,%rdx), %r10
    mov %r9, (%rdi)
    mov %edi, %ecx
    and $7, %ecx
    sub $8, %rcx
    sub %rcx, %rdi
    sub %rcx, %rsi
    add %rdx, %rcx
    shr $3, %rcx
    rep movsq
    mov %r8, (%r10)
19: cmpb $0, uaccess_smap(%rip)
    je 2f
    clac
2:  xor %eax, %eax
    ret

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max):
   the string's length (its NUL copied too), max if there is no NUL in the
   first max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
    xor %eax, %eax
    cmpb $0, uaccess_smap(%rip)
    je 3f
    stac
3:  cmp %rdx, %rax
    jae 5f
    movb (%rsi,%rax), %cl
    movb %cl, (%rdi,%rax)
    test %cl, %cl
    jz 5f
    inc %rax
    jmp 3b
5:  cmpb $0, uaccess_smap(%rip)
    je 6f
    clac
6:  ret

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one aligned
   load, so a futex word is never seen half changed; 0 or -EFAULT */
get_user_u32_raw:
    cmpb $0, uaccess_smap(%rip)
    je 8f
    stac
8:  movl (%rsi), %eax
    movl %eax, (%rdi)
    cmpb $0, uaccess_smap(%rip)
    je 9f
    clac
9:  xor %eax, %eax
    ret

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically; *seen = what it
   held; 0 or -EFAULT (futexes, robust lists) */
cmpxchg_user_u32_raw:
    mov %esi, %eax
    cmpb $0, uaccess_smap(%rip)
    je 10f
    stac
10: lock cmpxchg %edx, (%rdi)
    mov %eax, (%rcx)
    cmpb $0, uaccess_smap(%rip)
    je 11f
    clac
11: xor %eax, %eax
    ret

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
    cmpb $0, uaccess_smap(%rip)
    je 7f
    clac
7:  mov $-14, %rax
    ret
uaccess_end:

    .data
uaccess_smap:
    .byte 0

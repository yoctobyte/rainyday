/* Rainyday i686: the kernel's reads and writes of user memory (ticket 0024),
 * as x86-64's: a fault in [uaccess_start, uaccess_fault) that uvm_fault
 * cannot satisfy resumes at uaccess_fault (trap(), cpu.c), which returns
 * -EFAULT from the function that faulted. Each has pushed the same three
 * registers by then, and nothing else. With SMAP on (uaccess_smap) stac and
 * clac open user memory around each access. The arguments are at 16(%esp)
 * on; the lengths are 64 bits, of which 32 count. */
        .text
        .globl uaccess_start, uaccess_fault, uaccess_smap
        .globl copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
        .globl get_user_u32_raw, cmpxchg_user_u32_raw

        .macro OPEN
        pushl %esi
        pushl %edi
        pushl %ebx
        cmpb $0, uaccess_smap
        je 9f
        stac
9:
        .endm
        .macro CLOSE_RET
        cmpb $0, uaccess_smap
        je 9f
        clac
9:      popl %ebx
        popl %edi
        popl %esi
        ret
        .endm

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n),
   long copy_to_user_raw(void *dst, const void *src, uint64_t n) */
copy_from_user_raw:
copy_to_user_raw:
        OPEN
        movl 16(%esp), %edi
        movl 20(%esp), %esi
        movl 24(%esp), %ecx
        movl %ecx, %edx
        shrl $2, %ecx
        rep movsl
        movl %edx, %ecx
        andl $3, %ecx
        rep movsb
        xorl %eax, %eax
        CLOSE_RET

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        OPEN
        movl 16(%esp), %edi
        movl 20(%esp), %esi
        movl 24(%esp), %edx
        xorl %eax, %eax
1:      cmpl %edx, %eax
        jae 2f
        movb (%esi,%eax), %cl
        movb %cl, (%edi,%eax)
        testb %cl, %cl
        jz 2f
        incl %eax
        jmp 1b
2:      CLOSE_RET

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one load */
get_user_u32_raw:
        OPEN
        movl 16(%esp), %edi
        movl 20(%esp), %esi
        movl (%esi), %eax
        movl %eax, (%edi)
        xorl %eax, %eax
        CLOSE_RET

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically; *seen = what it
   held; 0 or -EFAULT */
cmpxchg_user_u32_raw:
        OPEN
        movl 16(%esp), %edi
        movl 20(%esp), %eax
        movl 24(%esp), %edx
        movl 28(%esp), %esi
        lock cmpxchgl %edx, (%edi)
        movl %eax, (%esi)
        xorl %eax, %eax
        CLOSE_RET

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        movl $-14, %eax
        CLOSE_RET

        .data
uaccess_smap:
        .byte 0

/* Rainyday s390x: the kernel's reads and writes of user memory (ticket 0024).
   A program's memory is in another address space, so nothing but MVCOS here
   reaches it: r0 says that one side is in the primary space. A fault
   in [uaccess_start, uaccess_fault) that uvm_fault cannot satisfy
   resumes at uaccess_fault (trap(), cpu.c), which returns -EFAULT from the
   function that faulted: so these keep nothing on the stack. The two
   that need one word whole are in vm.c. */
        .text
        .globl uaccess_start, uaccess_fault
        .globl copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n): 0, or
   -EFAULT; copy_to_user_raw the same */
copy_to_user_raw:
        llilh   %r0, 1                  /* the destination: the program's */
        j       1f
copy_from_user_raw:
        lghi    %r0, 1                  /* the source */
1:      mvcos   0(%r2), 0(%r3), %r4     /* (4096 bytes at most) */
        jz      2f
        aghi    %r4, -4096
        la      %r2, 4095(%r2)
        la      %r2, 1(%r2)
        la      %r3, 4095(%r3)
        la      %r3, 1(%r3)
        j       1b
2:      lghi    %r2, 0
        br      %r14

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        lghi    %r0, 1
        lghi    %r5, 1
        lgr     %r1, %r2
        agr     %r4, %r2                /* the end */
3:      clgr    %r1, %r4
        je      4f
        mvcos   0(%r1), 0(%r3), %r5
        cli     0(%r1), 0
        je      4f
        la      %r1, 1(%r1)
        la      %r3, 1(%r3)
        j       3b
4:      sgr     %r1, %r2
        lgr     %r2, %r1
        br      %r14

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        lghi    %r2, -14
        br      %r14

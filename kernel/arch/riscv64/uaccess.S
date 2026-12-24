/* Rainyday riscv64: the kernel's reads and writes of user memory (ticket
 * 0024), as on x86-64: a fault in [uaccess_start, uaccess_fault) that
 * uvm_fault cannot satisfy resumes at uaccess_fault (trap(), cpu.c), which
 * returns -EFAULT from the function that faulted: so these keep nothing on
 * the stack. The range is the table. sstatus.SUM, which lets the kernel
 * touch a program's pages, is on here alone. */
#include "asm/trap.h"
        .text
        .globl uaccess_start, uaccess_fault
        .globl copy_from_user_raw, copy_to_user_raw, strncpy_from_user_raw
        .globl get_user_u32_raw, cmpxchg_user_u32_raw

uaccess_start:

/* long copy_from_user_raw(void *dst, const void *src, uint64_t n): 0, or
   -EFAULT; copy_to_user_raw the same. Words where both are aligned alike (a
   misaligned load may be the firmware's to emulate, slowly) */
copy_from_user_raw:
copy_to_user_raw:
        li      t6, SR_SUM
        csrs    sstatus, t6
        xor     t0, a0, a1
        andi    t0, t0, REGBYTES - 1
        bnez    t0, 4f
1:      andi    t0, a0, REGBYTES - 1               /* to a word's start */
        beqz    t0, 2f
        beqz    a2, 5f
        lbu     t1, 0(a1)
        sb      t1, 0(a0)
        addi    a1, a1, 1
        addi    a0, a0, 1
        addi    a2, a2, -1
        j       1b
2:      li      t0, 4 * REGBYTES
        bltu    a2, t0, 3f
        REG_L   t1, 0(a1)
        REG_L   t2, REGBYTES(a1)
        REG_L   t3, (2 * REGBYTES)(a1)
        REG_L   t4, (3 * REGBYTES)(a1)
        REG_S   t1, 0(a0)
        REG_S   t2, REGBYTES(a0)
        REG_S   t3, (2 * REGBYTES)(a0)
        REG_S   t4, (3 * REGBYTES)(a0)
        addi    a1, a1, 4 * REGBYTES
        addi    a0, a0, 4 * REGBYTES
        addi    a2, a2, -4 * REGBYTES
        j       2b
3:      li      t0, REGBYTES
        bltu    a2, t0, 4f
        REG_L   t1, 0(a1)
        REG_S   t1, 0(a0)
        addi    a1, a1, REGBYTES
        addi    a0, a0, REGBYTES
        addi    a2, a2, -REGBYTES
        j       3b
4:      beqz    a2, 5f
        lbu     t1, 0(a1)
        sb      t1, 0(a0)
        addi    a1, a1, 1
        addi    a0, a0, 1
        addi    a2, a2, -1
        j       4b
5:      csrc    sstatus, t6
        li      a0, 0
        ret

/* long strncpy_from_user_raw(char *dst, const char *src, uint64_t max): the
   string's length (its NUL copied too), max if there is no NUL in the first
   max bytes, or -EFAULT. Each byte read once. */
strncpy_from_user_raw:
        li      t6, SR_SUM
        csrs    sstatus, t6
        li      t0, 0
1:      bgeu    t0, a2, 2f
        lbu     t1, 0(a1)
        add     t2, a0, t0
        sb      t1, 0(t2)
        beqz    t1, 2f
        addi    a1, a1, 1
        addi    t0, t0, 1
        j       1b
2:      csrc    sstatus, t6
        mv      a0, t0
        ret

/* long get_user_u32_raw(uint32_t *dst, const uint32_t *src): one load */
get_user_u32_raw:
        li      t6, SR_SUM
        csrs    sstatus, t6
        lw      t0, 0(a1)
        csrc    sstatus, t6
        sw      t0, 0(a0)
        li      a0, 0
        ret

/* long cmpxchg_user_u32_raw(uint32_t *uaddr, uint32_t old, uint32_t nv,
   uint32_t *seen): *uaddr = nv if it is old, atomically (a full barrier);
   *seen = what it held; 0 or -EFAULT */
cmpxchg_user_u32_raw:
        li      t6, SR_SUM
        csrs    sstatus, t6
#if __riscv_xlen == 64
        sext.w  a1, a1
#endif
1:      lr.w    t0, (a0)
        bne     t0, a1, 2f
        sc.w.rl t1, a2, (a0)
        bnez    t1, 1b
2:      fence   rw, rw
        csrc    sstatus, t6
        sw      t0, 0(a3)
        li      a0, 0
        ret

/* a fault above: the function returns -EFAULT to its caller */
uaccess_fault:
        li      t6, SR_SUM
        csrc    sstatus, t6
        li      a0, -14
        ret

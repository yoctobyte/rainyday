/*
 * Rainyday riscv64 and riscv32: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
#include "asm/trap.h"

        .text
        .globl suspend_save, suspend_jump
suspend_save:
        REG_S   ra, 0 * REGBYTES(a0)
        REG_S   s0, 1 * REGBYTES(a0)
        REG_S   s1, 2 * REGBYTES(a0)
        REG_S   s2, 3 * REGBYTES(a0)
        REG_S   s3, 4 * REGBYTES(a0)
        REG_S   s4, 5 * REGBYTES(a0)
        REG_S   s5, 6 * REGBYTES(a0)
        REG_S   s6, 7 * REGBYTES(a0)
        REG_S   s7, 8 * REGBYTES(a0)
        REG_S   s8, 9 * REGBYTES(a0)
        REG_S   s9, 10 * REGBYTES(a0)
        REG_S   s10, 11 * REGBYTES(a0)
        REG_S   s11, 12 * REGBYTES(a0)
        REG_S   sp, 13 * REGBYTES(a0)
        li      a0, 0
        ret

suspend_jump:
        REG_L   ra, 0 * REGBYTES(a0)
        REG_L   s0, 1 * REGBYTES(a0)
        REG_L   s1, 2 * REGBYTES(a0)
        REG_L   s2, 3 * REGBYTES(a0)
        REG_L   s3, 4 * REGBYTES(a0)
        REG_L   s4, 5 * REGBYTES(a0)
        REG_L   s5, 6 * REGBYTES(a0)
        REG_L   s6, 7 * REGBYTES(a0)
        REG_L   s7, 8 * REGBYTES(a0)
        REG_L   s8, 9 * REGBYTES(a0)
        REG_L   s9, 10 * REGBYTES(a0)
        REG_L   s10, 11 * REGBYTES(a0)
        REG_L   s11, 12 * REGBYTES(a0)
        REG_L   sp, 13 * REGBYTES(a0)
        li      a0, 1
        ret

/*
 * The last step, copied to a page of its own and entered at its physical
 * address: hib_stub(list, the direct map's distance, the image's satp,
 * hib_woken, stack, this hart). Paging off, then each page of the list copied
 * to its place. Position independent; no stack, and nothing of the kernel's.
 * The way out as boot.S's mmu_on: nothing is mapped here by the image's
 * tables, and the fault goes to stvec.
 */
        .globl hib_stub, hib_stub_end
hib_stub:
        csrw    satp, zero
        sfence.vma
1:      beqz    a0, 5f
        sub     a0, a0, a1
        REG_L   a6, 0(a0)                       /* the next node; how many pairs (64 bits each: here their low part) */
        REG_L   a7, 8(a0)
        addi    t6, a0, 16
2:      beqz    a7, 4f
        REG_L   t0, 0(t6)                       /* where to, where from */
        REG_L   t1, 8(t6)
        addi    t6, t6, 16
        sub     t0, t0, a1
        sub     t1, t1, a1
        li      t2, 4096
        add     t2, t2, t0
3:      REG_L   t3, 0(t1)
        REG_L   t4, REGBYTES(t1)
        REG_S   t3, 0(t0)
        REG_S   t4, REGBYTES(t0)
        REG_L   t3, 2 * REGBYTES(t1)
        REG_L   t4, 3 * REGBYTES(t1)
        REG_S   t3, 2 * REGBYTES(t0)
        REG_S   t4, 3 * REGBYTES(t0)
        addi    t0, t0, 4 * REGBYTES
        addi    t1, t1, 4 * REGBYTES
        bltu    t0, t2, 3b
        addi    a7, a7, -1
        j       2b
4:      mv      a0, a6
        j       1b
5:      fence   rw, rw
        fence.i
        mv      sp, a4
        csrw    stvec, a3
        sfence.vma
        csrw    satp, a2
        nop
6:      j       6b
hib_stub_end:

        .balign 4
        .globl hib_woken
hib_woken:
        sfence.vma
        fence.i
        la      tp, cpu_entries                 /* CPU 0 */
        csrw    sscratch, zero
        la      t0, trap_entry
        csrw    stvec, t0
        li      s0, 0
        mv      a0, a5
        call    hib_landed

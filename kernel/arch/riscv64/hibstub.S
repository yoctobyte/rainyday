/*
 * Rainyday riscv64: hibernation (hibernate.c). suspend_save keeps the
 * callee-saved registers and the stack, and returns 0; suspend_jump, on the
 * machine that came back, returns from that suspend_save once more, with 1.
 */
        .text
        .globl suspend_save, suspend_jump
suspend_save:
        sd      ra, 0(a0)
        sd      s0, 8(a0)
        sd      s1, 16(a0)
        sd      s2, 24(a0)
        sd      s3, 32(a0)
        sd      s4, 40(a0)
        sd      s5, 48(a0)
        sd      s6, 56(a0)
        sd      s7, 64(a0)
        sd      s8, 72(a0)
        sd      s9, 80(a0)
        sd      s10, 88(a0)
        sd      s11, 96(a0)
        sd      sp, 104(a0)
        li      a0, 0
        ret

suspend_jump:
        ld      ra, 0(a0)
        ld      s0, 8(a0)
        ld      s1, 16(a0)
        ld      s2, 24(a0)
        ld      s3, 32(a0)
        ld      s4, 40(a0)
        ld      s5, 48(a0)
        ld      s6, 56(a0)
        ld      s7, 64(a0)
        ld      s8, 72(a0)
        ld      s9, 80(a0)
        ld      s10, 88(a0)
        ld      s11, 96(a0)
        ld      sp, 104(a0)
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
        ld      a6, 0(a0)                       /* the next node; how many pairs */
        ld      a7, 8(a0)
        addi    t6, a0, 16
2:      beqz    a7, 4f
        ld      t0, 0(t6)                       /* where to, where from */
        ld      t1, 8(t6)
        addi    t6, t6, 16
        sub     t0, t0, a1
        sub     t1, t1, a1
        li      t2, 4096
        add     t2, t2, t0
3:      ld      t3, 0(t1)
        ld      t4, 8(t1)
        sd      t3, 0(t0)
        sd      t4, 8(t0)
        ld      t3, 16(t1)
        ld      t4, 24(t1)
        sd      t3, 16(t0)
        sd      t4, 24(t0)
        addi    t0, t0, 32
        addi    t1, t1, 32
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

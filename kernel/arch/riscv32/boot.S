/*
 * Rainyday riscv32: the way in, as riscv64's (arch/riscv64/boot.S): Linux's
 * RISC-V Image, loaded at a 4 MiB boundary within the first 128 MiB of RAM,
 * entered by the firmware (SBI) in supervisor mode with paging off, a0 = the
 * hart's number, a1 = the device tree's physical address; the other harts
 * wait in the firmware (HSM). Here: the first page table, paging on, and
 * kmain in the high half.
 *
 * The table (Sv32: 1024 entries of 4 MiB): the image at KERNEL_VMA, 32 MiB;
 * in the direct map, which begins at ram_base, the pieces with the image and
 * with the device tree (ram.c adds the rest of RAM).
 */

#include "asm/layout.h"
#include "asm/trap.h"

#define LEAF    0xEF                    /* V R W X G A D */
#define LEAF_NX 0xE7
#define PIECE   (0x400000 >> 2)         /* the next 4 MiB, in an entry */

        .section .head.text, "ax"
        .option norvc
        .option norelax
        .globl _start
_start:
        j       start
        .word   0
        .balign 8
        .quad   0x400000                /* text_offset */
        .quad   _image_size             /* with the bss (the linker script) */
        .quad   0                       /* little-endian */
        .long   2                       /* version 0.2 */
        .long   0
        .quad   0
        .ascii  "RISCV\0\0\0"
        .ascii  "RSC\x05"
        .long   0

start:
        csrw    sie, zero
        csrci   sstatus, SR_SIE
        mv      s4, a0                  /* the hart */
        mv      s5, a1                  /* the device tree */

        lla     t0, __bss_start
        lla     t1, _end
1:      sw      zero, 0(t0)
        addi    t0, t0, 4
        bltu    t0, t1, 1b

        lla     s3, _start              /* where the image is */
        li      s6, KERNEL_VMA
        sub     s6, s6, s3              /* from there to where it is linked */
        li      s7, ~0x07FFFFFF
        and     s7, s7, s3              /* RAM begins there: ram_base */

        lla     t0, boot_pgd
        srli    t2, s3, 2
        ori     t2, t2, LEAF
        li      t3, (KERNEL_VMA >> 22) * 4
        add     t3, t3, t0
        li      t4, PIECE
        li      t5, IMAGE_MAX >> 22
2:      sw      t2, 0(t3)
        add     t2, t2, t4
        addi    t3, t3, 4
        addi    t5, t5, -1
        bnez    t5, 2b

        mv      a2, s3
        lla     a3, _end
        call    map_ram
        mv      a2, s5
        li      a3, 0x200000            /* (a tree is at most 2 MiB) */
        add     a3, a3, s5
        call    map_ram

        call    mmu_on                  /* (back in the high half) */

        la      t0, kernel_delta
        sw      s3, 0(t0)
        la      t0, ram_base
        sw      s7, 0(t0)
        la      t0, boot_dtb
        sw      s5, 0(t0)
        la      t0, boot_hart
        sw      s4, 0(t0)
        la      tp, cpu_entries         /* CPU 0 */
        la      sp, boot_stack_top
        li      s0, 0
        call    cpu_vectors
        call    stack_canary_init
        mv      a0, s5                  /* kmain(the tree, 0): 64 bits each */
        li      a1, 0
        li      a2, 0
        li      a3, 0
        call    kmain
3:      wfi
        j       3b

/* the 4 MiB pieces from a2's to a3's into the direct map (t0: boot_pgd);
   what is out of its reach: left out. Uses t1-t4 */
map_ram:
        srli    t1, a2, 22
        slli    t1, t1, 22              /* the piece */
1:      sub     t2, t1, s7
        li      t3, DIRECT_MAP_SIZE
        bgeu    t2, t3, 2f
        srli    t2, t2, 22
        slli    t2, t2, 2
        add     t2, t2, t0
        li      t3, (KERNEL_LOW >> 22) * 4
        add     t2, t2, t3
        srli    t3, t1, 2
        ori     t3, t3, LEAF_NX
        sw      t3, 0(t2)
2:      li      t4, 0x400000
        add     t1, t1, t4
        bltu    t1, a3, 1b
        ret

/* paging on with boot_pgd; returns to the caller's high address. The next
   fetch after satp is written finds nothing mapped where this runs, and the
   fault goes to stvec: the high half. s6: the distance. Uses t0-t2. (RAM is
   mapped at its own address too, on a board where the two are the same, as
   QEMU's: not to be run, so a fault as well.) */
mmu_on:
        lla     t0, 1f
        add     t0, t0, s6
        csrw    stvec, t0
        lla     t1, boot_pgd
        srli    t1, t1, 12
        li      t2, 1 << 31             /* Sv32 */
        or      t1, t1, t2
        sfence.vma
        csrw    satp, t1
        nop
        .balign 4
1:      sfence.vma
        add     ra, ra, s6
        ret

/* another hart (SBI HSM hart_start; smp.c): paging off, a0 = its number, a1 =
   its index */
        .globl secondary_start
secondary_start:
        csrw    sie, zero
        csrci   sstatus, SR_SIE
        mv      s4, a1
        lla     s3, _start
        li      s6, KERNEL_VMA
        sub     s6, s6, s3
        call    mmu_on
        la      tp, cpu_entries
        slli    t0, s4, 6               /* (sizeof struct cpu_entry) */
        add     tp, tp, t0
        sw      s4, 8(tp)
        la      t0, secondary_stack
        lw      sp, 0(t0)
        li      s0, 0
        call    cpu_vectors
        call    secondary_main
1:      wfi
        j       1b

/* this hart's way into the kernel */
cpu_vectors:
        csrw    sscratch, zero
        la      t0, trap_entry
        csrw    stvec, t0
        ret

        .section .data
        .balign 8
        .globl kernel_delta, boot_dtb, boot_hart, ram_base
kernel_delta:   .quad 0
boot_dtb:       .quad 0
boot_hart:      .quad 0
ram_base:       .quad 0

        .section .bss.pages, "aw", %nobits
        .balign 4096
        .globl boot_pgd, boot_stack, boot_stack_top
boot_pgd:       .skip 4096
boot_stack:     .skip 65536
boot_stack_top:

/*
 * Rainyday riscv64: the way in. The image is Linux's RISC-V Image (its
 * boot-image-header.rst): a 64-byte header, loaded at a 2 MiB boundary,
 * entered by the firmware (SBI) in supervisor mode with paging off, a0 = the
 * hart's number, a1 = the device tree's physical address; the other harts
 * wait in the firmware (HSM). Here: the first page tables, paging on, and
 * kmain in the high half.
 *
 * The table (Sv39): the image at KERNEL_VMA (2 MiB pages, 64 MiB of them),
 * and in the direct map the GiBs that hold the image and the device tree
 * (arch/common/vm.c adds the rest of RAM once it has read the tree).
 */

#include "asm/layout.h"
#include "asm/trap.h"

#define LEAF    0xEF                    /* V R W X G A D */
#define LEAF_NX 0xE7

        .section .head.text, "ax"
        .option norvc
        .globl _start
_start:
        .short  0x5A4D                  /* code0: c.li s4, -13, whose bytes are "MZ": a PE program for UEFI */
        .option push
        .option rvc
        .option norelax
        j       start_far
        .balign 8
        .option pop
        .quad   0x200000                /* text_offset */
        .quad   _image_size             /* with the bss (the linker script) */
        .quad   0                       /* little-endian */
        .long   2                       /* version 0.2 */
        .long   0
        .quad   0
        .ascii  "RISCV\0\0\0"
        .ascii  "RSC\x05"
        .long   pe - _start

        /* the PE32+ headers (UEFI 2.10, 2.1.1; the PE format's own names), the
           file's offsets the same as memory's; efi_entry: arch/common/efi_stub.c */
        .balign 8
pe:     .ascii  "PE\0\0"
        .short  0x5064, 2               /* Machine: RISCV64; sections */
        .long   0, 0, 0
        .short  sections - optional
        .short  0x206                   /* an executable, without line numbers and debug data */
optional:
        .short  0x20B                   /* PE32+ */
        .byte   2, 0
        .long   _pe_text_size, _pe_data_size, 0
        .long   _pe_entry
        .long   0x1000                  /* BaseOfCode */
        .quad   0                       /* ImageBase */
        .long   0x1000, 0x1000          /* SectionAlignment, FileAlignment */
        .short  0, 0
        .short  3, 0                    /* the image's version: 3 on, loaders offer the initramfs by LoadFile2 */
        .short  0, 0
        .long   0
        .long   _image_size, 0x1000     /* SizeOfImage, SizeOfHeaders */
        .long   0
        .short  10, 0x100               /* an EFI application; NX_COMPAT */
        .quad   0, 0, 0, 0              /* stack and heap */
        .long   0, 6
        .quad   0, 0, 0, 0, 0, 0        /* the directories: none */
sections:
        .ascii  ".text\0\0\0"
        .long   _pe_text_size, 0x1000, _pe_text_size, 0x1000, 0, 0
        .short  0, 0
        .long   0x60000020              /* code, executed and read */
        .ascii  ".data\0\0\0"
        .long   _pe_data_all, _pe_data, _pe_data_size, _pe_data, 0, 0
        .short  0, 0
        .long   0xC0000040              /* read and written */
        .balign 4096

/* efi_enter(kernel, tree, bytes, hart): UEFI has let go; paging off (it maps
   memory where it is), and the kernel copied to a0 */
        .globl  efi_enter
efi_enter:
        csrw    sie, zero
        csrci   sstatus, SR_SIE
        fence   rw, rw
        fence.i
        mv      t0, a0
        mv      a0, a3
        csrw    satp, zero
        sfence.vma
        jr      t0

start_far:

start:
        csrw    sie, zero
        csrci   sstatus, SR_SIE
        mv      s4, a0                  /* the hart */
        mv      s5, a1                  /* the device tree */

        lla     t0, __bss_start
        lla     t1, _end
1:      sd      zero, 0(t0)
        addi    t0, t0, 8
        bltu    t0, t1, 1b

        lla     s3, _start              /* where the image is */
        li      s6, KERNEL_VMA
        sub     s6, s6, s3              /* from there to where it is linked */

        /* the image: top slot 510, 32 pages of 2 MiB */
        lla     t0, boot_pgd
        lla     t1, image_pmd
        srli    t2, t1, 2
        ori     t2, t2, 1
        li      t3, 510 * 8
        add     t3, t3, t0
        sd      t2, 0(t3)
        srli    t2, s3, 2
        ori     t2, t2, LEAF
        li      t3, 32
        li      t4, 0x200000 >> 2
2:      sd      t2, 0(t1)
        add     t2, t2, t4
        addi    t1, t1, 8
        addi    t3, t3, -1
        bnez    t3, 2b

        /* the direct map: the GiBs of the image and of the tree */
        mv      a2, s3
        call    map_gib
        lla     a2, _end
        call    map_gib
        mv      a2, s5
        call    map_gib
        li      a2, 0x200000            /* (a tree is at most 2 MiB) */
        add     a2, a2, s5
        call    map_gib

        call    mmu_on                  /* (back in the high half) */

        la      t0, kernel_delta
        sd      s3, 0(t0)
        la      t0, boot_dtb
        sd      s5, 0(t0)
        la      t0, boot_hart
        sd      s4, 0(t0)
        la      tp, cpu_entries         /* CPU 0 */
        la      sp, boot_stack_top
        li      s0, 0
        call    cpu_vectors
        call    stack_canary_init
        mv      a0, s5
        li      a1, 0
        call    kmain
3:      wfi
        j       3b

/* the GiB of physical address a2 into the direct map (t0: boot_pgd); past
   its 128 GiB: left out. Uses t2, t3 */
map_gib:
        srli    t2, a2, 30
        li      t3, 128
        bgeu    t2, t3, 1f
        slli    t3, t2, 3
        add     t3, t3, t0
        slli    t2, t2, 28              /* (the GiB's page number, in an entry's place) */
        ori     t2, t2, LEAF_NX
        li      t4, 256 * 8
        add     t3, t3, t4
        sd      t2, 0(t3)
1:      ret

/* paging on with boot_pgd; returns to the caller's high address. The next
   fetch after satp is written finds nothing mapped where this runs, and the
   fault goes to stvec: the high half. s6: the distance. Uses t0-t2 */
mmu_on:
        lla     t0, 1f
        add     t0, t0, s6
        csrw    stvec, t0
        lla     t1, boot_pgd
        srli    t1, t1, 12
        li      t2, 8 << 60             /* Sv39 */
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
        sd      s4, 16(tp)
        la      t0, secondary_stack
        ld      sp, 0(t0)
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
        .globl kernel_delta, boot_dtb, boot_hart
kernel_delta:   .quad 0
boot_dtb:       .quad 0
boot_hart:      .quad 0

        .section .bss.pages, "aw", %nobits
        .balign 4096
        .globl boot_pgd, boot_stack, boot_stack_top
boot_pgd:       .skip 4096
image_pmd:      .skip 4096
boot_stack:     .skip 65536
boot_stack_top:

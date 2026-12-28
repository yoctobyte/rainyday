/*
 * Rainyday armv6: the way in, for an ARM1176. The image has the header of a
 * zImage, so a Raspberry Pi's firmware (kernel.img) and U-Boot's bootz take
 * it as well as QEMU's -kernel: entered with the MMU and the data cache off,
 * r2 = the device tree's physical address, at a 16 KiB boundary within the
 * first 128 MiB of RAM, below 2 GiB. Here: the first page table, the MMU on,
 * and kmain in the high half.
 *
 * The table (short descriptors: 32-bit entries, one per MiB): boot_l1, both
 * the kernel's (TTBR1, its upper half) and, for the moment the MMU comes
 * on, the identity map of the MiBs the image is in (its lower half; TTBR0
 * after that is empty_l1 or a program's 8 KiB):
 *   the image at KERNEL_VMA, in pages (image_l2): its text read-only, the
 *   rest not executable; in the direct map the MiBs with the device tree
 *   and the image (vm.c adds the rest of RAM)
 */

#include "config.h"
#include "asm/layout.h"

/* C, B: write-back; AP and APX: the kernel's alone */
#define SECT_NORMAL     0x40E           /* 1 MiB, read, write, run */
#define SECT_XN         0x41E
#define PAGE_TEXT       0x21E           /* 4 KiB, read-only */
#define PAGE_DATA       0x01F           /* read, write, not run */
#define TABLE           1

        .syntax unified
        .arm

        .macro PA rd, sym
        ldr     \rd, =\sym
        add     \rd, \rd, r7
        .endm

/* CONFIG_EARLY_SERIAL=y (make's command line; not for use): for a board that says
   nothing at all, a letter on both serial ports at each step (their speed
   as the firmware set it): R started, T the tables are made, M the MMU is
   on, K into the kernel proper, whose own lines follow */
#ifdef CONFIG_EARLY_SERIAL
        .macro  EARLY c
        mov     r11, r0
        mov     r0, #\c
        bl      early
        mov     r0, r11
        .endm
#else
        .macro  EARLY c
        .endm
#endif

        .section .head.text, "ax"
        .globl _start
_start:
        .rept 8
        mov     r0, r0
        .endr
        b       start
        .word   0x016F2818              /* zImage */
        .word   0                       /* it starts wherever it is */
        .word   _image_file             /* and is this long */
        .word   0x04030201              /* little-endian */

start:
        cpsid   aif, #0x13
        mov     r10, r2                 /* the device tree */
        adr     r8, _start              /* where the image is */
        ldr     r7, =_start
        sub     r7, r8, r7
        EARLY   'R'

        PA      r0, __bss_start
        PA      r1, _end
        mov     r2, #0
        mov     r3, #0
1:      strd    r2, r3, [r0], #8
        cmp     r0, r1
        blo     1b

        /* the image: its level-2 tables, then its pages */
        PA      r0, boot_l1
        ldr     r2, =(KERNEL_VMA >> 20) * 4
        add     r2, r0, r2
        PA      r3, image_l2
        orr     r4, r3, #TABLE
        mov     r5, #(IMAGE_MAX >> 20)
2:      str     r4, [r2], #4
        add     r4, r4, #1024
        subs    r5, r5, #1
        bne     2b
        mov     r4, r8
        PA      r5, __data_start
        PA      r6, _end
3:      cmp     r4, r5
        ldrlo   r2, =PAGE_TEXT
        ldrhs   r2, =PAGE_DATA
        orr     r2, r2, r4
        str     r2, [r3], #4
        add     r4, r4, #4096
        cmp     r4, r6
        blo     3b

        /* the direct map: the tree's MiBs (at most 2 MiB long), the image's;
           RAM begins at a multiple of 128 MiB. The image's also as they are */
        and     r9, r8, #0xF8000000
        mov     r4, r10
        bl      map_piece
        add     r4, r10, #0x100000
        bl      map_piece
        add     r4, r10, #0x200000
        bl      map_piece
        lsr     r4, r8, #20
        lsl     r4, r4, #20
4:      bl      map_piece
        ldr     r2, =SECT_NORMAL
        orr     r2, r2, r4
        str     r2, [r0, r4, lsr #18]
        add     r4, r4, #0x100000
        cmp     r4, r6
        blo     4b

        EARLY   'T'
#ifdef CONFIG_EARLY_SERIAL
        ldr     r2, =0x20200416         /* (the MiB with the ports where it is, till vm_init: a device's) */
        str     r2, [r0, #0x202 * 4]
#endif
        /* the MMU on */
        mov     r1, #0
        mcr     p15, 0, r1, c7, c7, 0   /* both caches: nothing in them is ours */
        mcr     p15, 0, r1, c7, c10, 4  /* DSB */
        mcr     p15, 0, r1, c8, c7, 0   /* the TLBs */
        mcr     p15, 0, r1, c2, c0, 2   /* TTBCR: TTBR0 for everything */
        mcr     p15, 0, r0, c2, c0, 0
        mcr     p15, 0, r0, c2, c0, 1
        mcr     p15, 0, r1, c13, c0, 1  /* CONTEXTIDR: ASID 0 */
        mov     r2, #1
        mcr     p15, 0, r2, c3, c0, 0   /* DACR: domain 0, the kernel's (asm/insn.h) */
        mrc     p15, 0, r0, c1, c0, 2   /* CPACR: VFP on */
        orr     r0, r0, #0xF << 20
        mcr     p15, 0, r0, c1, c0, 2
        mcr     p15, 0, r1, c7, c5, 4
        mov     r0, #1 << 30
        .fpu    vfpv2
        vmsr    fpexc, r0
        ldr     r0, =vectors
        mcr     p15, 0, r0, c12, c0, 0  /* VBAR (an ARM1176 has it) */
        mrc     p15, 0, r0, c1, c0, 0   /* SCTLR: M, C, branch prediction, I, unaligned accesses, ARMv6's entries */
        ldr     r1, =(1 | 1 << 2 | 1 << 11 | 1 << 12 | 1 << 22 | 1 << 23)
        orr     r0, r0, r1
        ldr     r1, =(1 << 1 | 1 << 8 | 1 << 9 | 1 << 13 | 1 << 15 | 1 << 24 | 1 << 25 | 1 << 28 | 1 << 29)
        bic     r0, r0, r1              /* not A, S, R, V, L4, VE, EE, TRE, AFE */
        mov     r1, #0
        mcr     p15, 0, r0, c1, c0, 0
        mcr     p15, 0, r1, c7, c5, 4
        ldr     pc, =high
        .ltorg

#ifdef CONFIG_EARLY_SERIAL
/* r0 to the PL011 and the small port. Uses r1-r3 */
early:  ldr     r1, =0x20201000
        mov     r2, #0x100000
1:      ldr     r3, [r1, #0x18]
        tst     r3, #1 << 5             /* full */
        subsne  r2, r2, #1
        bne     1b
        str     r0, [r1]
        ldr     r1, =0x20215040
        mov     r2, #0x100000
2:      ldr     r3, [r1, #0x14]
        tst     r3, #1 << 5             /* room */
        bne     3f
        subs    r2, r2, #1
        bne     2b
3:      str     r0, [r1]
        bx      lr
        .ltorg
#endif

/* the MiB with physical address r4 into the direct map (r0 boot_l1, r9
   where RAM begins), outside its reach: left out. Uses r2, r3, r12 */
map_piece:
        subs    r2, r4, r9
        bxlo    lr
        cmp     r2, #DIRECT_MAP_SIZE
        bxhs    lr
        add     r2, r2, #KERNEL_LOW
        lsr     r2, r2, #20
        lsr     r3, r4, #20
        lsl     r3, r3, #20
        ldr     r12, =SECT_XN
        orr     r3, r3, r12
        str     r3, [r0, r2, lsl #2]
        bx      lr
        .ltorg

        .text
high:
        EARLY   'M'
        ldr     r0, =kernel_delta
        str     r8, [r0]
        ldr     r0, =boot_dtb
        str     r10, [r0]
        ldr     r0, =ram_base
        str     r9, [r0]
        mov     r0, #0
        mcr     p15, 0, r0, c13, c0, 4  /* TPIDRPRW: CPU 0 */
        ldr     sp, =boot_stack_top
        mov     r11, #0
        mov     lr, #0
        bl      stack_canary_init
        EARLY   'K'
        mov     r11, #0
        mov     r0, #0
        mov     r2, #0
        mov     r3, #0
        bl      kmain
1:      b       1b
        .ltorg

        .section .data
        .balign 8
        .globl  kernel_delta, boot_dtb, ram_base
kernel_delta:   .quad 0
boot_dtb:       .quad 0
ram_base:       .quad 0

        .section .bss.pages, "aw", %nobits
        .balign 16384
        .globl  boot_l1, empty_l1, boot_stack, boot_stack_top
boot_l1:        .skip 16384
empty_l1:       .skip 8192              /* TTBR0 while no process's space is loaded */
image_l2:       .skip (IMAGE_MAX >> 20) * 1024
boot_stack:     .skip 65536
boot_stack_top:

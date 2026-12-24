/*
 * Rainyday s390x: the way in, as Linux's kernel is entered (QEMU's -kernel
 * with an ELF file): at 0x10000, 64-bit addresses, no translation. The loader
 * fills in the parameter area at 0x10400: the initrd's place and size at
 * +8 and +16, the command line at +0x80 (its room at +0x30). Other CPUs
 * come by SIGP restart (smp.c), without translation too.
 */

#include "asm/trap.h"
#include "s390.h"

        .section .head.text, "ax"
        .globl _start, boot_params
_start:
        j       1f
        .org    0x400
boot_params:
        .quad   0, 0, 0
        .org    0x430
        .quad   1024
        .org    0x480
        .space  1024
1:      larl    %r1, __bss_start
        larl    %r2, _end
        lghi    %r0, 0
2:      stg     %r0, 0(%r1)
        la      %r1, 8(%r1)
        clgr    %r1, %r2
        jl      2b
        larl    %r15, boot_stack_top - FRAME
        stg     %r0, 0(%r15)
        brasl   %r14, boot_map          /* the kernel's tables, this CPU's page */
        larl    %r1, boot_crs
        lctlg   %c0, %c15, 0(%r1)
        larl    %r1, 3f
        lpswe   0(%r1)                  /* translation on, at the image's own addresses */
        .balign 8
3:      .quad   PSW_KERNEL, 4f
4:      llihh   %r1, DIRECT_MAP_HI
        ogr     %r15, %r1
        llilh   %r13, LOWCORE_HI
        lam     %a0, %a1, 0x2E0(%r13)
        brasl   %r14, stack_canary_init
        lghi    %r2, 0
        lghi    %r3, 0
        brasl   %r14, kmain
5:      j       5b

/* another CPU: its prefix page is made (smp.c); no translation */
        .globl  secondary_start
secondary_start:
        larl    %r1, boot_crs
        lctlg   %c0, %c15, 0(%r1)
        larl    %r1, 6f
        lpswe   0(%r1)
        .balign 8
6:      .quad   PSW_KERNEL, 7f
7:      llilh   %r13, LOWCORE_HI
        lam     %a0, %a1, 0x2E0(%r13)
        lg      %r15, 0x2D0(%r13)
        aghi    %r15, -FRAME
        lghi    %r0, 0
        stg     %r0, 0(%r15)
        brasl   %r14, secondary_main
8:      j       8b

        .section .data
        .balign 8
        .globl  kernel_delta
kernel_delta:   .quad 0x10000

        .section .bss.pages, "aw", %nobits
        .balign 4096
        .globl  boot_stack, boot_stack_top
boot_stack:     .skip 65536
boot_stack_top:

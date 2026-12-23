/*
 * Rainyday i686: where another CPU starts, as arch/x86_64/trampoline.S: smp.c
 * copies this to TRAMP (a page below 1 MiB) and sends the CPU there. Real
 * mode, protected mode, paging with the tables and control registers smp.c
 * filled in, then its entry (ap_main) on the stack it was given.
 */
#include "asm/layout.h"

#define TRAMP 0x7000
#define OFF(x) (TRAMP + ((x) - ap_tramp_start))
        .text
        .code16
        .globl ap_tramp_start
ap_tramp_start:
        cli
        cld
        xorw %ax, %ax
        movw %ax, %ds
        lgdtl OFF(tgdt_ptr)
        movl %cr0, %eax
        orl $1, %eax
        movl %eax, %cr0
        ljmpl $8, $OFF(t32)
        .code32
t32:
        movw $16, %ax
        movw %ax, %ds
        movw %ax, %es
        movw %ax, %ss
        movl OFF(ap_tramp_cr4), %eax
        movl %eax, %cr4
        movl OFF(ap_tramp_cr3), %eax
        movl %eax, %cr3
        movl OFF(ap_tramp_efer), %eax   /* (no-execute; a CPU without it has no such register) */
        testl %eax, %eax
        jz 1f
        movl $0xC0000080, %ecx
        xorl %edx, %edx
        wrmsr
1:      movl OFF(ap_tramp_cr0), %eax
        movl %eax, %cr0
        ljmp $8, $OFF(paged)
paged:
        movl OFF(ap_tramp_stack), %esp
        pushl $0                        /* (as if called) */
        movl OFF(ap_tramp_entry), %eax
        jmp *%eax
        .balign 8
tgdt:
        .quad 0
        .quad 0x00CF9A000000FFFF
        .quad 0x00CF92000000FFFF
tgdt_ptr:
        .word 23
        .long OFF(tgdt)
        .balign 8
        .globl ap_tramp_cr3, ap_tramp_cr0, ap_tramp_cr4, ap_tramp_efer, ap_tramp_stack, ap_tramp_entry
ap_tramp_cr3:   .long 0
ap_tramp_cr0:   .long 0
ap_tramp_cr4:   .long 0
ap_tramp_efer:  .long 0
ap_tramp_stack: .quad 0
ap_tramp_entry: .quad 0
        .globl ap_tramp_end
ap_tramp_end:

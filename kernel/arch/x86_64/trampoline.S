/*
 * Rainyday x86-64: where another CPU starts. smp.c copies this to TRAMP (a page
 * below 1 MiB) and sends the CPU there (INIT, STARTUP): it begins in real
 * mode at TRAMP:0, goes to protected mode, turns paging on with the page
 * tables, control registers and EFER smp.c filled in below, far-jumps to
 * 64-bit code, and jumps to its entry (ap_main; or, waking from S3, where
 * the firmware sends the boot CPU: suspend.c) on the stack it was given.
 * The firmware's waking vector is TRAMP itself: real mode, CS 0x700, which
 * nothing here depends on (DS 0, absolute addresses). Until then
 * every address is TRAMP plus the offset in this page.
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
        movl $0xC0000080, %ecx
        movl OFF(ap_tramp_efer), %eax
        xorl %edx, %edx
        wrmsr
        movl OFF(ap_tramp_cr0), %eax
        movl %eax, %cr0
        ljmp $24, $OFF(t64)
        .code64
t64:
        movq OFF(ap_tramp_stack), %rsp
        pushq $0                        /* (as if called: the ABI's alignment) */
        movq OFF(ap_tramp_entry), %rax
        jmp *%rax
        .balign 8
tgdt:
        .quad 0
        .quad 0x00CF9A000000FFFF
        .quad 0x00CF92000000FFFF
        .quad 0x00AF9A000000FFFF
tgdt_ptr:
        .word 31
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

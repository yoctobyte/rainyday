/*
 * Rainyday x86-64 boot: multiboot (v1) entry, 32-bit protected mode -> long mode,
 * then into the higher-half kernel.
 *
 * The loader (QEMU -kernel, GRUB under BIOS or UEFI, a PVH loader) puts the
 * image at physical 1 MiB and jumps to start32 in 32-bit protected mode,
 * paging off, EAX = 0x2BADB002 (Multiboot) or 0x36D76289 (Multiboot2) or
 * 0x336EC578 (PVH, set by pvh_start32), EBX = its information (physical). Both headers are here: QEMU -kernel reads only
 * the first kind, GRUB's multiboot2 the second (which carries the ACPI
 * tables' address under UEFI, where they are not in BIOS memory). The kernel is linked at KERNEL_VMA + 1 MiB,
 * so until paging is on every address here is V2P(symbol).
 *
 * Boot page tables (2 MiB pages):
 *   0x0000000000000000 -> phys 0..1 GiB   identity, only to survive the switch
 *   0xFFFF800000000000 -> phys 0..4 GiB   the direct map (P2V/V2P)
 *   0xFFFFFFFF80000000 -> phys 0..1 GiB   the kernel image (-mcmodel=kernel)
 * kmain drops the identity map once it runs high.
 *
 * GAS syntax: the GNU toolchain (the reference) and pxx build this same file.
 */

#include "asm/layout.h"

#define MB_MAGIC    0x1BADB002
#define MB_FLAGS    0x00010003          /* page-aligned modules, memory map, address fields */

#define CR0_PE      (1 << 0)
#define CR0_MP      (1 << 1)
#define CR0_EM      (1 << 2)
#define CR0_WP      (1 << 16)
#define CR0_PG      (1 << 31)
#define CR4_PAE     (1 << 5)
#define CR4_OSFXSR  (1 << 9)
#define CR4_OSXMMEXCPT (1 << 10)
#define MSR_EFER    0xC0000080
#define EFER_SCE    (1 << 0)
#define EFER_LME    (1 << 8)
#define PTE_P       (1 << 0)
#define PTE_W       (1 << 1)
#define PTE_PS      (1 << 7)

#define V2P(x)      ((x) - KERNEL_VMA)

        .section .multiboot, "a"        /* placed first: within the first 8 KiB */
        .balign 4
mb_header:
        .long MB_MAGIC
        .long MB_FLAGS
        .long -(MB_MAGIC + MB_FLAGS)    /* checksum */
        .long V2P(mb_header)            /* header_addr */
        .long V2P(__executable_start)   /* load_addr */
        .long V2P(_edata)               /* load_end_addr */
        .long V2P(_end)                 /* bss_end_addr: the loader zeroes the bss */
        .long V2P(start32)              /* entry_addr */

#define MB2_MAGIC   0xE85250D6
        .balign 8
mb2_header:
        .long MB2_MAGIC
        .long 0                         /* i386: 32-bit protected mode */
        .long mb2_end - mb2_header
        .long -(MB2_MAGIC + (mb2_end - mb2_header))
        .balign 8                       /* the address tag: load as Multiboot does */
        .word 2, 0
        .long 24
        .long V2P(mb2_header)
        .long V2P(__executable_start)
        .long V2P(_edata)
        .long V2P(_end)
        .balign 8                       /* the entry address tag */
        .word 3, 0
        .long 12
        .long V2P(start32)
        .balign 8                       /* under UEFI: keep its boot services (optional) */
        .word 7, 1
        .long 8
        .balign 8                       /* ... and enter here, in 64-bit mode (efi.c) */
        .word 9, 1
        .long 12
        .long V2P(efi_start64)
        .balign 8                       /* a framebuffer, please (optional: under */
        .word 5, 1                      /* UEFI there is no text screen; the loader */
        .long 20                        /* picks the size) */
        .long 0, 0, 32
        .balign 8                       /* the end */
        .word 0, 0
        .long 8
mb2_end:

/* PVH (the Xen/x86 direct boot ABI: cloud-hypervisor, Firecracker, QEMU's
   microvm): an ELF note gives the physical 32-bit entry, entered as
   start32 is, with EBX = struct hvm_start_info; EAX is set here to its
   magic number so kmain can tell. */
#define XEN_ELFNOTE_PHYS32_ENTRY 18
#define PVH_MAGIC 0x336EC578
        .section .note.Xen, "a", @note
        .balign 4
        .long 4                         /* namesz */
        .long 8                         /* descsz */
        .long XEN_ELFNOTE_PHYS32_ENTRY
        .asciz "Xen"
        .balign 4
        .quad V2P(pvh_start32)

        .text
        .code32
pvh_start32:
        movl $PVH_MAGIC, %eax
        jmp start32

        .globl start32
start32:
        cli
        movl %ebx, %esi                 /* the loader's information: kmain's arguments */
        movl %eax, %ebp                 /* (its magic number) */
        movl $V2P(boot_stack_top), %esp

        /* four PDs, 2048 x 2 MiB = phys 0..4 GiB */
        movl $V2P(boot_pd), %edi
        movl $(PTE_P | PTE_W | PTE_PS), %eax
        movl $2048, %ecx
1:      movl %eax, (%edi)
        addl $0x200000, %eax
        addl $8, %edi
        loop 1b

        /* direct map: PDPT[0..3] -> the four PDs */
        movl $V2P(boot_pdpt_direct), %edi
        movl $V2P(boot_pd), %eax
        orl $(PTE_P | PTE_W), %eax
        movl $4, %ecx
2:      movl %eax, (%edi)
        addl $4096, %eax
        addl $8, %edi
        loop 2b

        /* identity and kernel image: one PDPT entry each -> the first PD */
        movl $V2P(boot_pd), %eax
        orl $(PTE_P | PTE_W), %eax
        movl %eax, V2P(boot_pdpt_low)
        movl %eax, V2P(boot_pdpt_high) + 510 * 8

        movl $V2P(boot_pdpt_low), %eax
        orl $(PTE_P | PTE_W), %eax
        movl %eax, V2P(boot_pml4)
        movl $V2P(boot_pdpt_direct), %eax
        orl $(PTE_P | PTE_W), %eax
        movl %eax, V2P(boot_pml4) + 256 * 8
        movl $V2P(boot_pdpt_high), %eax
        orl $(PTE_P | PTE_W), %eax
        movl %eax, V2P(boot_pml4) + 511 * 8

        lgdt V2P(boot_gdt_ptr32)

        movl %cr4, %eax
        orl $(CR4_PAE | CR4_OSFXSR | CR4_OSXMMEXCPT), %eax
        movl %eax, %cr4
        movl $V2P(boot_pml4), %eax
        movl %eax, %cr3

        movl $MSR_EFER, %ecx
        rdmsr
        orl $(EFER_LME | EFER_SCE), %eax
        wrmsr

        movl %cr0, %eax
        andl $~CR0_EM, %eax
        orl $(CR0_PG | CR0_WP | CR0_MP | CR0_PE), %eax
        movl %eax, %cr0

        ljmp $KERNEL_CS, $V2P(start64_low)

        .code64
start64_low:                            /* 64-bit, still at the physical address */
        movabsq $start64, %rax
        jmp *%rax

/* GRUB under UEFI, boot services kept (the header's tags 7 and 9): 64-bit
   mode on the firmware's page tables (memory mapped 1:1), interrupts as
   the firmware has them, RAX = the magic, RBX = the information, at this
   physical address. The kernel image is mapped high as start32 maps it,
   in a copy of the firmware's top table (efi_pml4: the firmware's own
   mappings stay), so efi_stub (efi.c) runs as kernel code and calls the
   firmware. Then, boot services ended, the kernel's own tables as from
   start32, and start64. */
        .globl efi_start64
efi_start64:
        cld
        movq %rax, %r12                 /* (kept across the calls) */
        movq %rbx, %r13
        leaq boot_pd(%rip), %rdi        /* four PDs, 2048 x 2 MiB = phys 0..4 GiB */
        movq $(PTE_P | PTE_W | PTE_PS), %rax
        movl $2048, %ecx
1:      movq %rax, (%rdi)
        addq $0x200000, %rax
        addq $8, %rdi
        decl %ecx
        jnz 1b
        leaq boot_pd(%rip), %rax        /* the kernel image: PDPT_high[510] -> the first PD */
        orq $(PTE_P | PTE_W), %rax
        leaq boot_pdpt_high(%rip), %rdi
        movq %rax, 510 * 8(%rdi)
        movq %cr3, %rsi                 /* the firmware's top table, copied */
        andq $-4096, %rsi
        leaq efi_pml4(%rip), %rdi
        movl $512, %ecx
        rep movsq
        leaq boot_pdpt_high(%rip), %rax
        orq $(PTE_P | PTE_W), %rax
        leaq efi_pml4(%rip), %rdi
        movq %rax, 511 * 8(%rdi)
        movq %rdi, %cr3
        movabsq $efi_high, %rax
        jmp *%rax
efi_high:
        andq $-16, %rsp                 /* (the firmware's stack, aligned for the call) */
        movq %r13, %rdi
        call efi_stub
        cli
        movq $boot_stack_top, %rsp
        /* the rest of start32's tables: the direct map (PDPT_direct[0..3]
           -> the four PDs), the identity map (PDPT_low[0] -> the first) */
        movabsq $boot_pdpt_direct, %rdi
        movl $V2P(boot_pd), %eax
        orl $(PTE_P | PTE_W), %eax
        movl $4, %ecx
2:      movq %rax, (%rdi)
        addq $4096, %rax
        addq $8, %rdi
        decl %ecx
        jnz 2b
        movl $V2P(boot_pd), %eax
        orl $(PTE_P | PTE_W), %eax
        movabsq $boot_pdpt_low, %rdi
        movq %rax, (%rdi)
        movabsq $boot_pml4, %rdi
        movl $V2P(boot_pdpt_low), %eax
        orl $(PTE_P | PTE_W), %eax
        movq %rax, (%rdi)
        movl $V2P(boot_pdpt_direct), %eax
        orl $(PTE_P | PTE_W), %eax
        movq %rax, 256 * 8(%rdi)
        movl $V2P(boot_pdpt_high), %eax
        orl $(PTE_P | PTE_W), %eax
        movq %rax, 511 * 8(%rdi)
        movl $MSR_EFER, %ecx            /* SYSCALL, as start32 has it */
        rdmsr
        orl $EFER_SCE, %eax
        wrmsr
        lgdt boot_gdt_ptr64
        pushq $KERNEL_CS                /* (CS from our GDT) */
        movabsq $3f, %rax
        pushq %rax
        lretq
3:      movl $V2P(boot_pml4), %eax
        movq %rax, %cr3
        movl %r13d, %esi                /* as start32 leaves them for start64 */
        movl %r12d, %ebp
        jmp start64

/* a firmware function: fn(a1..a6) in the Microsoft x64 convention (the
   first four in RCX, RDX, R8, R9, the rest on the stack after 32 bytes
   of shadow space); called by C as efi_call(fn, a1, ..., a6) */
        .globl efi_call
efi_call:
        pushq %rbp
        movq %rsp, %rbp
        subq $64, %rsp
        andq $-16, %rsp
        movq 16(%rbp), %rax             /* a6 */
        movq %rax, 40(%rsp)
        movq %r9, 32(%rsp)              /* a5 */
        movq %rdi, %rax                 /* fn */
        movq %r8, %r9                   /* a4 */
        movq %rcx, %r8                  /* a3 */
        movq %rsi, %rcx                 /* a1 (a2 is in RDX already) */
        callq *%rax
        movq %rbp, %rsp
        popq %rbp
        ret

start64:                                /* the higher half */
        lgdt boot_gdt_ptr64
        movw $KERNEL_DS, %ax
        movw %ax, %ds
        movw %ax, %es
        movw %ax, %ss
        xorl %eax, %eax
        movw %ax, %fs
        movw %ax, %gs
        movq $boot_stack_top, %rsp
        movl %esi, %r12d                /* (kept across the call: callee-saved) */
        call stack_canary_init          /* before any C frame that returns (canary.c) */
        movl %r12d, %edi                /* zero-extends: the physical information */
        movl %ebp, %esi                 /* the magic number */
        call kmain
3:      cli
        hlt
        jmp 3b

        .data
        .balign 8
boot_gdt:
        .quad 0                         /* null */
        .quad 0                         /* (unused: KERNEL_CS is 0x10, as on Linux) */
        .quad 0x00AF9A000000FFFF        /* KERNEL_CS: 64-bit code, ring 0 */
        .quad 0x00CF92000000FFFF        /* KERNEL_DS: data, ring 0 */
boot_gdt_end:
boot_gdt_ptr32:
        .word boot_gdt_end - boot_gdt - 1
        .long V2P(boot_gdt)
boot_gdt_ptr64:
        .word boot_gdt_end - boot_gdt - 1
        .quad boot_gdt

        .bss
        .balign 4096
        /* the boot CPU's stack, first: below it nothing of the kernel's (it
           used to end at the page tables, which a deep boot, VirtualBox's
           ACPI under the pxx kernel, overwrote); main.c paints it and
           says at /init how much was used, and panics if its lowest 4 KiB
           were reached */
        .globl boot_stack
boot_stack:         .skip 65536
        .globl boot_stack_top
boot_stack_top:
        .globl boot_pml4
boot_pml4:          .skip 4096
        .globl boot_pdpt_low
boot_pdpt_low:      .skip 4096
boot_pdpt_direct:   .skip 4096
boot_pdpt_high:     .skip 4096
boot_pd:            .skip 4 * 4096
efi_pml4:           .skip 4096          /* (the firmware's top table and the kernel's slot) */

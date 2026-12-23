/*
 * Rainyday i686 boot: Multiboot (1 and 2) or PVH, 32-bit protected mode, then
 * PAE paging and the kernel's half. As arch/x86_64/boot.S, less its 64-bit
 * part: the image is always at physical 1 MiB.
 *
 * Boot page tables (2 MiB pages, all static):
 *   0x80000000 .. 0xDFFFFFFF -> phys 0 .. 1.5 GiB   the direct map (P2V/V2P)
 *   0xFC000000 .. 0xFDFFFFFF -> phys 0 .. 32 MiB    the kernel image
 *   0x00000000 .. 0x3FFFFFFF -> phys 0 .. 1 GiB     only until vm_init
 */

#include "asm/layout.h"

#define MB_MAGIC    0x1BADB002
#define MB_FLAGS    0x00010003          /* page-aligned modules, memory map, address fields */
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
        .balign 8                       /* a framebuffer, please (optional) */
        .word 5, 1
        .long 20
        .long 0, 0, 32
        .balign 8                       /* the end */
        .word 0, 0
        .long 8
mb2_end:

/* PVH: an ELF note gives the physical 32-bit entry */
#define XEN_ELFNOTE_PHYS32_ENTRY 18
#define PVH_MAGIC 0x336EC578
        .section .note.Xen, "a", @note
        .balign 4
        .long 4                         /* namesz */
        .long 4                         /* descsz */
        .long XEN_ELFNOTE_PHYS32_ENTRY
        .asciz "Xen"
        .balign 4
        .long V2P(pvh_start32)

        .text
pvh_start32:
        movl $PVH_MAGIC, %eax

        .globl start32
start32:
        cli
        cld
        movl %ebx, %esi                 /* the loader's information */
        movl %eax, %ebp                 /* its magic number */
        movl $V2P(boot_stack_top), %esp
        lgdt V2P(boot_gdt_ptr)          /* (the loader's GDT may be anywhere) */
        ljmp $KERNEL_CS, $V2P(1f)
1:      movw $KERNEL_DS, %ax
        movw %ax, %ds
        movw %ax, %es
        movw %ax, %ss
        xorl %eax, %eax
        movw %ax, %fs
        movw %ax, %gs

        /* the CPU: CPUID, and by it the time stamp counter, PAE and FXSAVE */
        pushfl
        popl %eax
        movl %eax, %ecx
        xorl $0x200000, %eax            /* EFLAGS.ID can change: CPUID is there */
        pushl %eax
        popfl
        pushfl
        popl %eax
        xorl %ecx, %eax
        testl $0x200000, %eax
        jz too_old
        movl $1, %eax
        cpuid
        movl %edx, %eax
        andl $0x01000050, %eax          /* TSC, PAE, FXSR */
        cmpl $0x01000050, %eax
        jne too_old

        /* the tables: the direct map (768 entries), the image (16) */
        movl $V2P(boot_pds) + 2 * 4096, %edi
        movl $0x83, %eax                /* present, writable, 2 MiB */
        movl $(DIRECT_MAP_SIZE >> 21), %ecx
2:      movl %eax, (%edi)
        addl $0x200000, %eax
        addl $8, %edi
        loop 2b
        movl $V2P(boot_pds) + (KERNEL_VMA >> 21) * 8, %edi
        movl $0x83, %eax
        movl $(IMAGE_MAX >> 21), %ecx
3:      movl %eax, (%edi)
        addl $0x200000, %eax
        addl $8, %edi
        loop 3b
        movl $V2P(boot_pds) + 2 * 4096 + 1, %eax       /* (a top entry: present, no other bit) */
        movl %eax, V2P(boot_pgd)
        movl %eax, V2P(boot_pgd) + 16
        addl $4096, %eax
        movl %eax, V2P(boot_pgd) + 24

        movl %cr4, %eax
        orl $0x220, %eax                /* PAE, OSFXSR */
        testl $(1 << 25), %edx          /* SSE: its exceptions too */
        jz 4f
        orl $0x400, %eax
4:      movl %eax, %cr4
        movl $V2P(boot_pgd), %eax
        movl %eax, %cr3
        movl %cr0, %eax
        andl $~0x4, %eax                /* no EM */
        orl $0x80010023, %eax           /* PG, WP, NE (x87 errors as exceptions), MP, PE */
        movl %eax, %cr0
        movl $start_high, %eax
        jmp *%eax

start_high:
        movl $boot_stack_top, %esp
        lgdt boot_gdt_ptr_high
        call stack_canary_init          /* before any C frame that returns (canary.c) */
        call vm_detect_nx               /* before anything is mapped: the screen, first (vm.c) */
        pushl $0                        /* kmain(uint64_t info, uint64_t magic) */
        pushl %ebp
        pushl $0
        pushl %esi
        xorl %ebp, %ebp
        pushl $0                        /* (as if called) */
        jmp kmain

/* no way to run here: said on the text screen and the first serial port */
too_old:
        movl $V2P(old_text), %esi
        movl $0xB8000, %edi
5:      lodsb
        testb %al, %al
        jz 7f
        movb $0x0F, %ah
        stosw
        movb %al, %bl
        movw $0x3FD, %dx
        movl $100000, %ecx
6:      inb %dx, %al
        testb $0x20, %al
        loopz 6b
        movw $0x3F8, %dx
        movb %bl, %al
        outb %al, %dx
        jmp 5b
7:      cli
        hlt
        jmp 7b

        .section .rodata
old_text: .asciz "Rainyday: this CPU is too old (it needs PAE and FXSAVE: a Pentium II or newer)\r\n"

        .data
        .balign 8
boot_gdt:                               /* cpu.c makes the real one */
        .skip KERNEL_CS
        .quad 0x00CF9A000000FFFF        /* KERNEL_CS */
        .quad 0x00CF92000000FFFF        /* KERNEL_DS */
boot_gdt_end:
boot_gdt_ptr:
        .word boot_gdt_end - boot_gdt - 1
        .long V2P(boot_gdt)
boot_gdt_ptr_high:
        .word boot_gdt_end - boot_gdt - 1
        .long boot_gdt

        .bss
        .balign 4096
        .globl boot_stack, boot_stack_top       /* (first: below it nothing of the kernel's; main.c checks it) */
boot_stack:         .skip 65536
boot_stack_top:
        .globl boot_pgd, boot_pds
boot_pgd:           .skip 4096          /* 4 entries */
boot_pds:           .skip 4 * 4096      /* for all 4 GiB (the lower two: unused) */

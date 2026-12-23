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
 * so until paging is on every address here is V2P(symbol) + the delta.
 *
 * The delta: where the image is less where it was linked (1 MiB). A
 * Multiboot2 loader may put it elsewhere (the relocatable tag: Limine
 * has no relocator and under UEFI the firmware often holds 1 MiB up);
 * start32 finds it with a call, the information's reserved word as a
 * four-byte stack (efi_start64 RIP-relative). Multiboot 1 and PVH load
 * at the linked addresses: 0. Kept in kernel_delta for C (image_phys).
 *
 * Boot page tables:
 *   0x0000000000000000 -> phys 0..1 GiB   identity, only to survive the switch (2 MiB pages)
 *   0xFFFF800000000000 -> phys 0..4 GiB   the direct map (P2V/V2P; 2 MiB pages)
 *   0xFFFFFFFF80000000 -> phys delta..+64 MiB  the kernel image (-mcmodel=kernel;
 *                                         4 KiB pages: the delta need not be 2 MiB aligned)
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
#define MB2_BOOT_MAGIC 0x36D76289
#define KIMAGE_PTS  32                  /* the kernel window: 32 x 2 MiB = 64 MiB of image */
#define KIMAGE_MAX_END 0x3FF00000       /* (all of it under 1 GiB: the identity map's) */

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
        .balign 8                       /* relocatable: anywhere from 1 MiB, the whole image */
        .word 10, 0                     /* below 1 GiB (the identity map), 4 KiB aligned, */
        .long 24                        /* as low as can be */
        .long 0x100000, KIMAGE_MAX_END, 0x1000, 1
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
        xorl %ebx, %ebx                 /* EBX: the delta (0: Multiboot 1, PVH) */
        cmpl $MB2_BOOT_MAGIC, %eax
        jne 4f
        leal 8(%esi), %esp              /* (the information's reserved word, a stack for one call) */
        call 5f
5:      popl %ebx
        movl $0, 4(%esi)
        subl $V2P(5b), %ebx
4:      leal V2P(boot_stack_top)(%ebx), %esp
        movl %ebx, V2P(kernel_delta)(%ebx)

        /* the kernel window: PTs mapping KERNEL_VMA up to phys delta up */
        leal V2P(boot_pt_kernel)(%ebx), %edi
        leal (PTE_P | PTE_W)(%ebx), %eax
        movl $(KIMAGE_PTS * 512), %ecx
6:      movl %eax, (%edi)
        movl $0, 4(%edi)
        addl $4096, %eax
        addl $8, %edi
        loop 6b
        leal V2P(boot_pd_kernel)(%ebx), %edi
        leal (V2P(boot_pt_kernel) + PTE_P + PTE_W)(%ebx), %eax
        movl $KIMAGE_PTS, %ecx
7:      movl %eax, (%edi)
        addl $4096, %eax
        addl $8, %edi
        loop 7b

        /* four PDs, 2048 x 2 MiB = phys 0..4 GiB */
        leal V2P(boot_pd)(%ebx), %edi
        movl $(PTE_P | PTE_W | PTE_PS), %eax
        movl $2048, %ecx
1:      movl %eax, (%edi)
        addl $0x200000, %eax
        addl $8, %edi
        loop 1b

        /* direct map: PDPT[0..3] -> the four PDs */
        leal V2P(boot_pdpt_direct)(%ebx), %edi
        leal (V2P(boot_pd) + PTE_P + PTE_W)(%ebx), %eax
        movl $4, %ecx
2:      movl %eax, (%edi)
        addl $4096, %eax
        addl $8, %edi
        loop 2b

        /* identity: the first PD; the kernel image: its own */
        leal (V2P(boot_pd) + PTE_P + PTE_W)(%ebx), %eax
        movl %eax, V2P(boot_pdpt_low)(%ebx)
        leal (V2P(boot_pd_kernel) + PTE_P + PTE_W)(%ebx), %eax
        movl %eax, V2P(boot_pdpt_high) + 510 * 8(%ebx)

        leal (V2P(boot_pdpt_low) + PTE_P + PTE_W)(%ebx), %eax
        movl %eax, V2P(boot_pml4)(%ebx)
        leal (V2P(boot_pdpt_direct) + PTE_P + PTE_W)(%ebx), %eax
        movl %eax, V2P(boot_pml4) + 256 * 8(%ebx)
        leal (V2P(boot_pdpt_high) + PTE_P + PTE_W)(%ebx), %eax
        movl %eax, V2P(boot_pml4) + 511 * 8(%ebx)

        leal V2P(boot_gdt)(%ebx), %eax  /* (the pointer's base: where the GDT is) */
        movl %eax, V2P(boot_gdt_ptr32) + 2(%ebx)
        lgdt V2P(boot_gdt_ptr32)(%ebx)

        movl %cr4, %eax
        orl $(CR4_PAE | CR4_OSFXSR | CR4_OSXMMEXCPT), %eax
        movl %eax, %cr4
        leal V2P(boot_pml4)(%ebx), %eax
        movl %eax, %cr3

        movl $MSR_EFER, %ecx
        rdmsr
        orl $(EFER_LME | EFER_SCE), %eax
        wrmsr

        movl %cr0, %eax
        andl $~CR0_EM, %eax
        orl $(CR0_PG | CR0_WP | CR0_MP | CR0_PE), %eax
        movl %eax, %cr0

        leal V2P(start64_low)(%ebx), %eax   /* (a far jump to a computed place: through the stack) */
        pushl $KERNEL_CS
        pushl %eax
        lret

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
        leaq efi_start64(%rip), %r14    /* R14: the delta (where we are less where linked) */
        subq $V2P(efi_start64), %r14
        movq %r14, kernel_delta(%rip)
        leaq boot_pt_kernel(%rip), %rdi /* the kernel window, as start32 makes it */
        leaq (PTE_P | PTE_W)(%r14), %rax
        movl $(KIMAGE_PTS * 512), %ecx
4:      movq %rax, (%rdi)
        addq $4096, %rax
        addq $8, %rdi
        decl %ecx
        jnz 4b
        leaq boot_pd_kernel(%rip), %rdi
        leaq (V2P(boot_pt_kernel) + PTE_P + PTE_W)(%r14), %rax
        movl $KIMAGE_PTS, %ecx
5:      movq %rax, (%rdi)
        addq $4096, %rax
        addq $8, %rdi
        decl %ecx
        jnz 5b
        leaq boot_pd(%rip), %rdi        /* four PDs, 2048 x 2 MiB = phys 0..4 GiB */
        movq $(PTE_P | PTE_W | PTE_PS), %rax
        movl $2048, %ecx
1:      movq %rax, (%rdi)
        addq $0x200000, %rax
        addq $8, %rdi
        decl %ecx
        jnz 1b
        leaq boot_pd_kernel(%rip), %rax /* the kernel image: PDPT_high[510] -> its PD */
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
        leaq (V2P(boot_pd) + PTE_P + PTE_W)(%r14), %rax
        movl $4, %ecx
2:      movq %rax, (%rdi)
        addq $4096, %rax
        addq $8, %rdi
        decl %ecx
        jnz 2b
        leaq (V2P(boot_pd) + PTE_P + PTE_W)(%r14), %rax
        movabsq $boot_pdpt_low, %rdi
        movq %rax, (%rdi)
        movabsq $boot_pml4, %rdi
        leaq (V2P(boot_pdpt_low) + PTE_P + PTE_W)(%r14), %rax
        movq %rax, (%rdi)
        leaq (V2P(boot_pdpt_direct) + PTE_P + PTE_W)(%r14), %rax
        movq %rax, 256 * 8(%rdi)
        leaq (V2P(boot_pdpt_high) + PTE_P + PTE_W)(%r14), %rax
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
3:      leaq V2P(boot_pml4)(%r14), %rax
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

/* a page fault while the firmware runs (efi.c's fill_in): the gate GRUB's
   tables made necessary. Mapped now: again; anything else is the
   firmware's own handler's, the stack as it came */
        .globl efi_fault
efi_fault:
        pushq %rax
        pushq %rcx
        pushq %rdx
        pushq %rsi
        pushq %rdi
        pushq %r8
        pushq %r9
        pushq %r10
        pushq %r11
        pushq %rbp
        movq %rsp, %rbp
        andq $-16, %rsp
        cld
        movq %cr2, %rdi
        call efi_map_missing
        movq %rbp, %rsp
        testl %eax, %eax
        popq %rbp
        popq %r11
        popq %r10
        popq %r9
        popq %r8
        popq %rdi
        popq %rsi
        popq %rdx
        popq %rcx
        popq %rax
        jz 1f
        addq $8, %rsp                   /* (the error code) */
        iretq
1:      pushq efi_old_fault(%rip)
        ret

start64:                                /* the higher half */
        /* CR0 as start32 sets it, whichever way we came: write protection
           (WP: the kernel's own writes obey a page's read-only bit, which
           copy on write depends on), MP, no EM. Under UEFI (efi_start64)
           CR0 is the firmware's, and its WP may be off (the NUC's was:
           every write the kernel made for a program went through
           read-only pages, past copy on write; ticket 0109) */
        movq %cr0, %rax
        andq $~CR0_EM, %rax
        orq $(CR0_WP | CR0_MP), %rax
        movq %rax, %cr0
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
        .balign 8
        .globl kernel_delta
kernel_delta:   .quad 0                 /* where the image is less where it was linked */

        .bss
        .balign 4096                    /* (no more: a multiboot loader copies the file flat, so .data's
                                           page in the file must be its page in memory; an 8 KiB
                                           aligned .bss made GNU ld skip one in memory only) */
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
boot_pd_kernel:     .skip 4096          /* the kernel window: KIMAGE_PTS entries used */
boot_pt_kernel:     .skip KIMAGE_PTS * 4096
        .globl efi_pml4
efi_pml4:           .skip 4096          /* (the firmware's top table and the kernel's slot) */

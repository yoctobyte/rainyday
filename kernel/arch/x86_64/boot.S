/*
 * Gibux x86-64 boot: multiboot (v1) entry, 32-bit protected mode -> long mode.
 *
 * QEMU's `-kernel` and GRUB load a multiboot image and jump to start32 in
 * 32-bit protected mode, paging off, EAX = 0x2BADB002, EBX = multiboot info.
 * We identity-map the first 1 GiB with 2 MiB pages, load a 64-bit GDT, enable
 * PAE + long mode + paging, and far-jump into 64-bit code, which calls kmain.
 *
 * The image is linked at 1 MiB. The multiboot address fields (flag bit 16)
 * tell the loader where the file goes, so it need not understand ELF64. They
 * use the symbols GNU ld's default script defines, which pxx --link defines
 * too: __executable_start (image start), _edata (end of the loaded bytes) and
 * _end (end of .bss; the loader zeroes from _edata to _end).
 *
 * GAS syntax, so the GNU toolchain (the reference) and pxx build the same file.
 */

#define MB_MAGIC    0x1BADB002
#define MB_FLAGS    0x00010000          /* bit 16: the address fields are valid */

#define KERNEL_CS   0x08
#define KERNEL_DS   0x10

#define CR0_PE      (1 << 0)
#define CR0_MP      (1 << 1)
#define CR0_EM      (1 << 2)
#define CR0_PG      (1 << 31)
#define CR4_PAE     (1 << 5)
#define CR4_OSFXSR  (1 << 9)
#define CR4_OSXMMEXCPT (1 << 10)
#define MSR_EFER    0xC0000080
#define EFER_LME    (1 << 8)
#define PTE_P       (1 << 0)
#define PTE_W       (1 << 1)
#define PTE_PS      (1 << 7)

        .section .multiboot, "a"        /* placed first: within the first 8 KiB */
        .balign 4
mb_header:
        .long MB_MAGIC
        .long MB_FLAGS
        .long -(MB_MAGIC + MB_FLAGS)    /* checksum */
        .long mb_header                 /* header_addr */
        .long __executable_start        /* load_addr */
        .long _edata                    /* load_end_addr */
        .long _end                      /* bss_end_addr */
        .long start32                   /* entry_addr */

        .text
        .code32
        .globl start32
start32:
        cli
        movl $boot_stack_top, %esp

        /* PML4[0] -> PDPT, PDPT[0] -> PD, PD[i] = i * 2 MiB (huge pages) */
        movl $pdpt, %eax
        orl $(PTE_P | PTE_W), %eax
        movl %eax, pml4
        movl $pd, %eax
        orl $(PTE_P | PTE_W), %eax
        movl %eax, pdpt
        movl $pd, %edi
        movl $(PTE_P | PTE_W | PTE_PS), %eax
        movl $512, %ecx
1:      movl %eax, (%edi)
        addl $0x200000, %eax
        addl $8, %edi
        loop 1b

        lgdt gdt_ptr

        movl %cr4, %eax
        orl $(CR4_PAE | CR4_OSFXSR | CR4_OSXMMEXCPT), %eax
        movl %eax, %cr4
        movl $pml4, %eax
        movl %eax, %cr3

        movl $MSR_EFER, %ecx
        rdmsr
        orl $EFER_LME, %eax
        wrmsr

        movl %cr0, %eax
        andl $~CR0_EM, %eax
        orl $(CR0_PG | CR0_MP | CR0_PE), %eax
        movl %eax, %cr0

        ljmp $KERNEL_CS, $start64

        .code64
start64:
        movw $KERNEL_DS, %ax
        movw %ax, %ds
        movw %ax, %es
        movw %ax, %ss
        xorl %eax, %eax
        movw %ax, %fs
        movw %ax, %gs
        movq $boot_stack_top, %rsp
        call kmain
2:      cli
        hlt
        jmp 2b

        .data
        .balign 8
gdt:
        .quad 0                         /* null */
        .quad 0x00AF9A000000FFFF        /* 0x08: 64-bit code, ring 0 */
        .quad 0x00CF92000000FFFF        /* 0x10: data, ring 0 */
gdt_end:
gdt_ptr:
        .word gdt_end - gdt - 1
        .quad gdt

        .bss
        .balign 4096
pml4:   .skip 4096
pdpt:   .skip 4096
pd:     .skip 4096
boot_stack:
        .skip 16384
boot_stack_top:

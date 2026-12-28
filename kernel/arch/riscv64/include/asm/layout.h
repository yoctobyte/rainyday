/* Rainyday riscv64 address-space layout: 4 KiB pages, Sv39 (every 64-bit
   RISC-V with an MMU has it): 256 GiB for a program, 256 GiB for the
   kernel, whose half of the top table every address space shares. Included
   by both C and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define KERNEL_VMA      0xFFFFFFFF80000000  /* the kernel image: phys kernel_delta maps here */
#define ARCH_KERNEL_DELTA                   /* (the loader puts the image anywhere: boot.S's kernel_delta) */
#define ARCH_IMAGE_OFFSET 0                 /* the image starts at KERNEL_VMA itself */
#define DIRECT_MAP      0xFFFFFFC000000000  /* RAM maps here (devices do not: ioremap): top slots 256.. */
#define DIRECT_MAP_SIZE 0x0000002000000000  /* 128 GiB; RAM past it is not used */
#define RAM_BASE        0x0
#define RAM_SIZE        DIRECT_MAP_SIZE
#define ARCH_DIRECT_MAP_GROWS               /* (it does not, but the allocator's tables are sized by the RAM there is) */
#define VMALLOC_BASE    0xFFFFFFE000000000  /* kmalloc's large blocks: 32 GiB */
#define VMALLOC_SIZE    0x0000000800000000
#define IOMAP_BASE      0xFFFFFFF000000000  /* device memory: 16 GiB */
#define IOMAP_SIZE      0x0000000400000000

#define USER_TOP        0x0000004000000000  /* end of the lower half */
#define USER_STACK_TOP  0x0000003FFFFFF000
#define USER_STACK_SIZE (8UL << 20)

/* 256 GiB is little: a program's base at two thirds of it, that and the mmap
   area random by 32 GiB each, so that the two never meet (elf.c) */
#define ARCH_PIE_BASE   0x0000002AAAAAA000
#define ARCH_ASLR_BITS  23

#define ARCH_IMAGE_TAKEN_OUT                 /* the image anywhere in RAM: dtb.c */
#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_SUSPEND                         /* and suspend to RAM, if the firmware can */
#define ARCH_ACPI_LINES                      /* arch/common/acpi_aml.c, with CONFIG_AML */
#define ACPI_GSI_BASE 0
#define ACPI_GSI_FIRST 1
#define EFI_ACPI_TREE                        /* efi_acpi.c: UEFI with ACPI and no device tree */
#define EFI_BOOT_HART                        /* efi_stub.c */
#define ARCH_MACHINE "riscv64"               /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE 243                      /* EM_RISCV */
#define ARCH_GENERIC_STAT                    /* struct stat, semid64_ds: asm-generic's */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_AUDIT 0xC00000F3                /* AUDIT_ARCH_RISCV64 */
#define ARCH_NO_STEP                         /* no single step: ptrace(PTRACE_SINGLESTEP) is EIO */
#define ARCH_NO_RESTORER                     /* struct sigaction has no sa_restorer */

#endif

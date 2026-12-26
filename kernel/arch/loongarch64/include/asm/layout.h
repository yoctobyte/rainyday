/* Rainyday loongarch64 address-space layout: 4 KiB pages, 4 levels, 48 bits.
   All of memory is mapped by a window of the CPU's (DMW1: cached, at
   0x9000...), the image there too; the page tables (PGDH) have the rest of
   the kernel's. Included by both C and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define DIRECT_MAP      0x9000000000000000
#define ARCH_TLB_STALE_PAIRS                 /* (boot.S: "not valid" pages go into the TLB: tlb.c) */
#define ARCH_IMAGE_OFFSET 0
#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_ACPI_LINES                     /* arch/common/acpi_aml.c, with CONFIG_AML */
#define ACPI_GSI_BASE 64                    /* (ACPI's number of the bridge's line 0) */
#define ACPI_GSI_FIRST 64
#define EFI_ACPI_TREE                       /* efi_acpi.c: UEFI with ACPI and no device tree */
#define EFI_KERNEL_AT 0x200000              /* (it is linked there; the firmware's own until it lets go) */
#define ARCH_KERNEL_DELTA                   /* (boot.S's kernel_delta: 0x200000 always) */
#define KERNEL_VMA      0x9000000000200000  /* the image, in the window at its own address */
#define RAM_BASE        0x0
#define RAM_SIZE        0x0000400000000000  /* at most 64 TiB */
#define DIRECT_MAP_SIZE RAM_SIZE
#define ARCH_DIRECT_MAP_GROWS               /* (the allocator's tables sized by the RAM there is) */
#define VMALLOC_BASE    0xFFFF800000000000  /* kmalloc's large blocks: 16 TiB */
#define VMALLOC_SIZE    0x0000100000000000
#define IOMAP_BASE      0xFFFFC00000000000  /* device memory: 1 TiB */
#define IOMAP_SIZE      0x0000010000000000

#define USER_TOP        0x0000800000000000  /* end of the lower half */
#define USER_STACK_TOP  0x00007FFFFFFFF000
#define USER_STACK_SIZE (8UL << 20)

#define ARCH_MACHINE "loongarch64"           /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE 258                      /* EM_LOONGARCH */
#define ARCH_GENERIC_STAT                    /* struct stat, semid64_ds: asm-generic's */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_AUDIT 0xC0000102                /* AUDIT_ARCH_LOONGARCH64 */
#define ARCH_NO_STEP                         /* no single step yet: ptrace(PTRACE_SINGLESTEP) is EIO */
#define ARCH_NO_RESTORER                     /* struct sigaction has no sa_restorer */

#endif

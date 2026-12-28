/* Rainyday aarch64 address-space layout: 4 KiB pages, 48-bit addresses, the
   user half through TTBR0 and the kernel's through TTBR1. Included by both C
   and assembly, so plain #defines only. */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

#define KERNEL_VMA      0xFFFFFFFF80000000  /* the kernel image: phys kernel_delta maps here */
#define ARCH_KERNEL_DELTA                   /* (the loader puts the image anywhere: boot.S's kernel_delta) */
#define ARCH_IMAGE_OFFSET 0                 /* the image starts at KERNEL_VMA itself */
#define DIRECT_MAP      0xFFFF800000000000  /* RAM maps here (devices do not: ioremap) */
#define DIRECT_MAP_SIZE 0x0000008000000000  /* 512 GiB: RAM below it is mapped by boot_read (vm.c) */
#define RAM_BASE        0x0                 /* the RAM the page allocator manages: */
#define RAM_SIZE        0x0000400000000000  /* at most 64 TiB */
#define ARCH_DIRECT_MAP_GROWS               /* RAM past 512 GiB: vm.c arch_direct_map */
#define VMALLOC_BASE    0xFFFFC00000000000  /* kmalloc's large blocks: level-0 slot 384 */
#define VMALLOC_SIZE    0x0000008000000000  /* one slot, 512 GiB */
#define IOMAP_BASE      0xFFFFC08000000000  /* device memory: slot 385 */
#define IOMAP_SIZE      0x0000008000000000

#define USER_TOP        0x0001000000000000  /* end of TTBR0's half */
#define USER_STACK_TOP  0x0000FFFFFFFFF000
#define USER_STACK_SIZE (8UL << 20)

#define ARCH_MACHINE "aarch64"               /* uname's machine, AT_PLATFORM */
#define ELF_MACHINE 183                      /* EM_AARCH64 */
#define ARCH_GENERIC_STAT                    /* struct stat, semid64_ds: asm-generic's */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_IMAGE_TAKEN_OUT                 /* the image anywhere in RAM, by UEFI near its end: dtb.c */
#define ARCH_HIBERNATE                       /* hibernate.c */
#define ARCH_GPIO_KEYS                       /* common/gpio_keys.c: a power button on a PL061 */
#define ARCH_SUSPEND                         /* and suspend to RAM, if the firmware can */
#define ARCH_ACPI_LINES                      /* acpi_aml.c, with CONFIG_AML */
#define ACPI_GSI_BASE 0                      /* (ACPI's number of a line is the GIC's; shared ones from 32) */
#define ACPI_GSI_FIRST 32
#define EFI_ACPI_TREE                        /* efi_acpi.c: UEFI with ACPI and no device tree */
#define ARCH_TTY_NAME "ttyAMA0"                /* another node for ttyS0 */
#define ARCH_AUDIT 0xC00000B7                /* AUDIT_ARCH_AARCH64 */

#endif

/* Gibux Xtensa (ESP32-S3) address space. There is no MMU in front of RAM:
   an address is the bus address, the same for the kernel and every
   program. Plain #defines only (assembly includes it). */
#ifndef GIBUX_ASM_LAYOUT_H
#define GIBUX_ASM_LAYOUT_H

#define KERNEL_VMA      0x0                 /* the image is where it runs */
#define DIRECT_MAP      0x0                 /* "physical" = virtual */

/* the RAM the page allocator manages: the internal SRAM's data view (the
   same bytes as the instruction view at +0x6F0000). The top part holds the
   ROM's data and stacks, and the bootloader's until it hands over. */
#define RAM_BASE        0x3FC88000
#define RAM_SIZE        0x00060000          /* to 0x3FCE8000 */
#define IRAM_DRAM_DELTA 0x006F0000          /* the instruction view of a data address */

/* user addresses: anywhere in RAM or flash's windows (the checks are the
   regions, not a boundary) */
#define USER_TOP        0x50000000UL
#define USER_STACK_SIZE (8UL << 10)
#define ELF_MACHINE     94                  /* EM_XTENSA: what programs must be */
#define ELF_PLATFORM    "xtensa"            /* AT_PLATFORM */
/* PSRAM, when there is some (psram.c): the page allocator's too, once
   internal RAM is down to its reserve (kept for what must be fast) */
#define ARCH_BULK_MEMORY    1
#define BULK_SRAM_RESERVE   16              /* pages */
#define USER_ILP32      1
#define ARCH_INITRAMFS_IN_ROM 1             /* the initramfs stays in flash: its files' pages (fs/initramfs.c) */                   /* programs' long and pointers: 32 bits (their structures' layout) */

#define ARCH_MACHINE "xtensa"                /* uname's machine, AT_PLATFORM */

#endif

/* Rainyday Xtensa (ESP32-S3) address space. There is no MMU in front of RAM:
   an address is the bus address, the same for the kernel and every
   program. Plain #defines only (assembly includes it). */
#ifndef RAINYDAY_ASM_LAYOUT_H
#define RAINYDAY_ASM_LAYOUT_H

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
#define USER_STACK_SIZE (32UL << 10)       /* without PT_GNU_STACK (Linux FDPIC: 128 KiB) */
#define ELF_MACHINE     94                  /* EM_XTENSA: what programs must be */
#define ELF_PLATFORM    "xtensa"            /* AT_PLATFORM */
/* PSRAM, when there is some (psram.c): the page allocator's too, once
   internal RAM is down to its reserve (kept for what must be fast) */
#define ARCH_BULK_MEMORY    1
#define BULK_SRAM_RESERVE   16              /* pages */
#define USER_ILP32      1                   /* programs' long and pointers: 32 bits (their structures' layout) */
#define ARCH_EPOLL_PADDED                    /* struct epoll_event not packed */
#define ARCH_INITRAMFS_IN_ROM 1             /* the initramfs stays in flash: its files' pages (fs/initramfs.c) */

/* The user window (window.c): 128 entries of the cache MMU (256..383, 64
   KiB each) that every process sees at the same addresses, mapped anew
   for the one running. A program linked there (ET_EXEC; tests/xtensa/
   prog-fixed.ld) runs its code in place from the initramfs in flash,
   shared, and has its data at a fixed address. The I- and D-bus see an
   entry at the same offset: code 0x43000000.., the same pages as data
   0x3D000000... Data and bss go at WIN_DATA (entries 320..383). */
#define ARCH_USER_WINDOW    1
#define WIN_FIRST           256
#define WIN_ENTRIES         128
#define WIN_PAGE            0x10000
#define WIN_DBUS            0x3D000000      /* 0x3C000000 + WIN_FIRST * 64K */
#define WIN_IBUS            0x43000000      /* 0x42000000 + WIN_FIRST * 64K */
#define WIN_DATA            0x3D400000      /* where programs' writable data starts */

#define ARCH_MACHINE "xtensa"                /* uname's machine, AT_PLATFORM */

#endif

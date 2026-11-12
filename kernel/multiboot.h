/* Gibux: the multiboot (v1) information structure the loader hands over.
   All addresses in it are physical. */
#ifndef GIBUX_MULTIBOOT_H
#define GIBUX_MULTIBOOT_H

#include <stdint.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002

#define MBI_FLAG_CMDLINE (1 << 2)
#define MBI_FLAG_MODS   (1 << 3)
#define MBI_FLAG_MMAP   (1 << 6)

struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower, mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr;
} __attribute__((packed));

struct multiboot_module {
    uint32_t mod_start, mod_end;
    uint32_t string;
    uint32_t reserved;
} __attribute__((packed));

/* `size` does not count itself: the next entry is at (char *)e + e->size + 4 */
struct multiboot_mmap_entry {
    uint32_t size;
    uint64_t addr, len;
    uint32_t type;                  /* 1 = available RAM */
} __attribute__((packed));

#endif

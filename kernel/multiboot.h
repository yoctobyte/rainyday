/* Rainyday: what the loader hands over. Multiboot (v1: QEMU -kernel, GRUB's
   `multiboot`) or Multiboot2 (GRUB's `multiboot2`, under BIOS or UEFI); all
   addresses in them are physical. arch/x86_64/multiboot.c reads either
   into struct bootinfo, which the rest of the kernel uses. */
#ifndef RAINYDAY_MULTIBOOT_H
#define RAINYDAY_MULTIBOOT_H

#include <stdint.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002
#define MULTIBOOT2_BOOTLOADER_MAGIC 0x36D76289
#define PVH_BOOT_MAGIC 0x336EC578       /* (set by boot.S's PVH entry; hvm_start_info's too) */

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

/* ---- what the kernel keeps of it ---- */

#define BOOT_MODS 8
#define BOOT_MMAP 128
#define BOOT_MODES 32

struct boot_region {
    uint64_t addr, len;
    uint32_t type;                  /* 1 = available RAM */
};

struct bootinfo {
    int multiboot2;
    char cmdline[1024];                 /* the arguments (without the kernel's path) */
    int nmods;
    struct { uint64_t start, end; } mods[BOOT_MODS];
    int nmmap;
    struct boot_region mmap[BOOT_MMAP];
    int rsdp_len;                   /* 0: none given (look for it the BIOS way) */
    uint8_t rsdp[36];               /* a copy of the ACPI root pointer (v1: 20 bytes, v2: 36) */
    uint64_t fb_addr;               /* a linear framebuffer the loader set up; 0: none */
    uint32_t fb_pitch, fb_width, fb_height;
    uint8_t fb_bpp, fb_type;        /* type 1: direct RGB, 2: EGA text */
    uint8_t fb_rpos, fb_rsize, fb_gpos, fb_gsize, fb_bpos, fb_bsize;   /* RGB: where each colour is */
    /* the firmware's word on the screen (UEFI: arch/x86_64/efi.c) */
    int nmodes;                     /* the sizes it offers; 0: not known */
    struct { uint32_t width, height; } modes[BOOT_MODES];
    uint32_t edid_len;              /* the monitor's EDID: base block and one extension */
    uint8_t edid[256];
    int efi;                        /* started by UEFI (boot services used, then ended): its word size, 64 or 32; 0: not (BIOS, PVH, DT) */
};

extern struct bootinfo boot;

/* read the loader's information (magic: EAX at entry) into boot; 0, or -1
   if there is none the kernel can use */
int boot_read(uint32_t magic, uint64_t info_phys);
int boot_ram(uint64_t pa, uint64_t len);     /* [pa, pa+len) is RAM in the map */

#endif

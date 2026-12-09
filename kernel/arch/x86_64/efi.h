/* Rainyday: what the UEFI stub (efi.c) found before boot services ended. */
#ifndef RAINYDAY_EFI_H
#define RAINYDAY_EFI_H

#include <stdint.h>
#include "../../multiboot.h"

#define EFI_MODES 64

struct efi_info {
    int used;                           /* the stub ran and ended boot services */
    char notes[512];                    /* what to say once there is a console */
    uint32_t gop_count;                 /* graphics outputs the firmware has */
    uint32_t nmodes;                    /* the sizes it offers (with a framebuffer) */
    struct { uint32_t width, height; } modes[EFI_MODES];
    uint32_t edid_len;                  /* the monitor's EDID (0: none) */
    uint8_t edid[512];
    uint64_t fb_addr;                   /* the screen as it is now; 0: none */
    uint32_t fb_pitch, fb_width, fb_height;
    uint8_t fb_bpp, fb_rpos, fb_rsize, fb_gpos, fb_gsize, fb_bpos, fb_bsize;
    int rsdp_len;
    uint8_t rsdp[36];
    int smbios_len;                     /* the SMBIOS entry point (3.0's, else 2.x's), copied; 0: none */
    uint8_t smbios[32];
    uint64_t map_size, desc_size;       /* the firmware's memory map, as read last */
    int nmmap, map_truncated;
    struct boot_region mmap[BOOT_MMAP];
};

extern struct efi_info efi_info;

#endif

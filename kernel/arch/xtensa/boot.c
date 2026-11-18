/* Rainyday Xtensa (ESP32-S3): what the loader hands over. The ESP-IDF
   bootloader passes nothing; the memory map is the chip's: the internal
   SRAM from the end of the kernel to where the ROM's data begins. (The
   bootloader's own memory, below that, is free once it has jumped.) The
   initramfs is built into the image, in flash. */
#include <stdint.h>
#include "asm/layout.h"
#include "../../multiboot.h"
#include "../../lib/string.h"

struct bootinfo boot;
extern char initramfs_start[], initramfs_end[];        /* initramfs.S */
extern const char boot_cmdline[];                       /* initramfs.S: make CMDLINE="..." */

int boot_read(uint32_t magic, uint64_t info)
{
    (void)magic; (void)info;
    memset(&boot, 0, sizeof boot);
    boot.nmmap = 1;
    boot.mmap[0].addr = RAM_BASE;
    boot.mmap[0].len = RAM_SIZE;
    boot.mmap[0].type = 1;
    for (unsigned i = 0; i < sizeof boot.cmdline - 1 && boot_cmdline[i]; i++)
        boot.cmdline[i] = boot_cmdline[i];
    if ((unsigned long)initramfs_end > (unsigned long)initramfs_start) {
        boot.nmods = 1;
        boot.mods[0].start = (uint64_t)(unsigned long)initramfs_start;
        boot.mods[0].end = (uint64_t)(unsigned long)initramfs_end;
    }
    return 0;
}

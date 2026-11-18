/* Rainyday Xtensa: the initramfs, built into the image (an ESP32 has no loader
   that hands over a module). It stays in flash, read through the cache
   (DROM); boot.c names it as the module. make INITRAMFS=file.cpio; without
   it, empty. */
        .section .rodata.initramfs, "a"
        .align 65536                    /* (its aligned files are read in place, programs' code run there) */
        .global initramfs_start
initramfs_start:
#ifdef INITRAMFS_FILE
        .incbin INITRAMFS_FILE
#endif
        .global initramfs_end
initramfs_end:

/* the command line: make CMDLINE="..." (boot.c) */
        .section .rodata.cmdline, "a"
        .global boot_cmdline
boot_cmdline:
        .incbin CMDLINE_FILE
        .byte 0

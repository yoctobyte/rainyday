/* Gibux Xtensa: the initramfs, built into the image (an ESP32 has no loader
   that hands over a module). It stays in flash, read through the cache
   (DROM); boot.c names it as the module. make INITRAMFS=file.cpio; without
   it, empty. */
        .section .rodata.initramfs, "a"
        .align 4
        .global initramfs_start
initramfs_start:
#ifdef INITRAMFS_FILE
        .incbin INITRAMFS_FILE
#endif
        .global initramfs_end
initramfs_end:

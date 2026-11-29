/* Rainyday on the ESP32-S3: an ESP-IDF app image, loaded by the stock
 * second-stage bootloader (ticket 0014; the rules, from ESP-IDF's
 * bootloader_support and measured in QEMU, in $RAINYDAY_PAYLOAD/esp32):
 *
 * - IRAM (0x40378000..) and DRAM (0x3FC88000..) are copied by the
 *   bootloader. They are the same SRAM seen twice (DRAM = IRAM - 0x6F0000),
 *   so the two must not use the same bytes: IRAM gets the first 64 KB, DRAM
 *   the rest. Both stay below the bootloader's own (IRAM 0x403CB700, DRAM
 *   0x3FCDB700).
 * - IROM (0x42000000..: code) and DROM (0x3C000000..: constants) are
 *   mapped from flash by the cache MMU, one table for both: they need
 *   different 64 KB pages. The bootloader maps the first IROM and the
 *   first DROM segment only. A flash segment's file offset equals its
 *   address modulo 64 KB (esptool pads for it); the 0x20 is the image's
 *   and the segment's headers.
 * - The app descriptor (esp_app_desc_t) opens the first DROM segment.
 * - The vectors want VECBASE 1 KB-aligned: the start of IRAM.
 */
ENTRY(call_start_cpu0)

SECTIONS
{
  /* IRAM: what runs while flash is busy or the cache is off, and the
     vectors and entry paths */
  .iram 0x40378000 : {
    _iram_start = ABSOLUTE(.);
    KEEP(*(.vectors))
    *(.iram1 .iram1.literal .iram1.text .iram1.text.* .iram1.*)
    *(.entry.literal .entry.text)
    /* the Wi-Fi libraries' (WIFI_BLOBS=, 0068): their interrupt and
       receive paths, as ESP-IDF places them (~45 KB) */
    *(.wifi0iram .wifi0iram.* .wifirxiram .wifirxiram.* .wifislprxiram .wifislprxiram.*)
    *(.wifislpiram .wifislpiram.* .wifiextrairam .wifiextrairam.* .wifiorslpiram .wifiorslpiram.*)
    _iram_end = ABSOLUTE(.);
  }

  /* DRAM: data and bss (at least 64 KB past the start of IRAM's alias) */
  .dram 0x3FC98000 : {
    _dram_start = ABSOLUTE(.);
    *(.data .data.* .sdata .sdata.*)
    *(.dram.data .dram.data.*)
    *(.dram1 .dram1.*)
    . = ALIGN(4);
    _data_end = ABSOLUTE(.);
  }
  _edata = .;
  .bss (NOLOAD) : {
    . = ALIGN(16);
    _bss_start = ABSOLUTE(.);
    *(.bss .bss.* .sbss .sbss.* COMMON)
    . = ALIGN(16);
    _bss_end = ABSOLUTE(.);
  }
  _end = .;
  ASSERT(_end <= 0x3FCDB700, "DRAM overlaps the bootloader")
  ASSERT(_iram_end <= 0x40388000, "IRAM overlaps DRAM's alias")

  /* IROM: the kernel's code, executed in place from flash */
  .irom 0x42000020 : {
    _irom_start = ABSOLUTE(.);
    *(.literal .text .literal.* .text.*)
    _irom_end = ABSOLUTE(.);
  }

  /* DROM: constants, on the linear pages after the code's */
  .drom 0x3C000020 + ALIGN(_irom_end - 0x42000000, 0x10000) : {
    _drom_start = ABSOLUTE(.);
    KEEP(*(.rodata_desc))
    *(.rodata .rodata.* .srodata .srodata.*)
    *(.rodata_wlog_*)                   /* (the Wi-Fi libraries' log strings) */
    _drom_end = ABSOLUTE(.);
  }
  /* the user window (window.c) starts at MMU entry 256: code, constants
     and the initramfs stay below it */
  ASSERT(_drom_end <= 0x3D000000, "the image reaches the user window (16 MiB)")

  /DISCARD/ : { *(.comment) *(.note.*) *(.xt.prop .xt.prop.*) *(.xt.lit .xt.lit.*) *(.xtensa.info) }
}

/* the ROM's (esp_rom/esp32s3/ld/esp32s3.rom.ld): used before the kernel's
   own console is up, and for the cache */
ets_printf             = 0x400005d0;
Cache_Invalidate_Addr  = 0x400016b0;
rom_Cache_WriteBack_Addr = 0x400016c8;
Cache_Invalidate_ICache_All = 0x400016d4;
Cache_Invalidate_DCache_All = 0x400016e0;
Cache_WriteBack_All    = 0x400016f8;
Cache_Suspend_DCache_Autoload = 0x40001734;
Cache_Resume_DCache_Autoload = 0x40001740;
Cache_Resume_DCache    = 0x400018c0;
esp_rom_opiflash_pin_config = 0x40000894;
esp_rom_opiflash_exec_cmd = 0x400008b8;
esp_rom_spi_set_dtr_swap_mode = 0x4000093c;
Cache_Set_IDROM_MMU_Size = 0x40001914;
rom_config_instruction_cache_mode = 0x40001a1c;
rom_config_data_cache_mode = 0x40001a28;

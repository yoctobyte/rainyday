/* Rainyday: a program for the ESP32-S3 at fixed addresses, in the user
   window (ticket 0014; kernel/arch/xtensa/include/asm/layout.h). Its code
   runs in place from the initramfs in flash (mkcpio.py --page-align puts
   it on a 64 KiB page), shared by every process running it; read-only data
   follows on the next pages, read through the data bus; data and bss are
   the process's own, at 0x3D400000. Link with
     ld -z max-page-size=0x10000 -e ENTRY -T prog-fixed.ld ...
   (no -pie: nothing is relocated). The code segment holds only code and
   literals (the instruction bus reads whole words alone). */
PHDRS {
  text PT_LOAD FILEHDR PHDRS FLAGS(5);
  rodata PT_LOAD FLAGS(4);
  data PT_LOAD FLAGS(6);
}
ENTRY(_start)
SECTIONS {
  . = 0x43000000 + SIZEOF_HEADERS;
  .text : ALIGN(4) { *(.literal .literal.* .text .text.*) } :text
  /* the next 64 KiB page, seen from the data bus (0x43000000.. and
     0x3D000000.. are the same window entries) */
  . = ALIGN(0x10000) - 0x43000000 + 0x3D000000;
  .rodata : ALIGN(4) { *(.rodata .rodata.* .got.loc) } :rodata
  ASSERT(. <= 0x3D400000, "code and read-only data over 4 MiB")
  . = 0x3D400000;
  .data : ALIGN(16) { *(.data .data.*) } :data
  .got : { *(.got .got.*) }
  .preinit_array : ALIGN(4) { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array)) PROVIDE_HIDDEN(__preinit_array_end = .); }
  .init_array : ALIGN(4) { PROVIDE_HIDDEN(__init_array_start = .); KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*))) KEEP(*(.init_array .ctors)) PROVIDE_HIDDEN(__init_array_end = .); }
  .fini_array : ALIGN(4) { PROVIDE_HIDDEN(__fini_array_start = .); KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*))) KEEP(*(.fini_array .dtors)) PROVIDE_HIDDEN(__fini_array_end = .); }
  .bss : { *(.bss .bss.* COMMON) }
  ASSERT(. <= 0x3D800000, "data and bss over 4 MiB")
  .xtensa.info 0 : { *(.xtensa.info) }
  .xt.lit 0 : { *(.xt.lit .xt.lit.*) }
  .xt.insn 0 : { *(.xt.insn .xt.insn.*) }
  .xt.prop 0 : { *(.xt.prop .xt.prop.*) }
  /DISCARD/ : { *(.comment) *(.note.*) *(.interp) *(.dynamic) *(.dynsym) *(.dynstr) *(.hash) *(.rela.*) }
}

/* Rainyday: how a program for the ESP32-S3 is laid out (ticket 0014). The
   S3 executes its internal SRAM only through the instruction bus's
   alias, and that bus allows nothing but aligned 32-bit loads: so the
   code (and its literals, read with l32r) is a segment of its own, and
   everything read as data (constants included) is in the other. The
   loader gives addresses in the code segment the instruction alias. */
PHDRS {
  text PT_LOAD FILEHDR PHDRS FLAGS(5);  /* (from address 0: what makes ld write ET_DYN) */
  data PT_LOAD FLAGS(6);
  dynamic PT_DYNAMIC;
}
ENTRY(_start)
SECTIONS {
  . = SIZEOF_HEADERS;
  .text : ALIGN(4) { *(.literal .literal.* .text .text.*) } :text
  . = ALIGN(16);
  .hash : { *(.hash) } :data
  .dynsym : { *(.dynsym) }
  .dynstr : { *(.dynstr) }
  .rela.dyn : { *(.rela.*) }
  .rodata : { *(.rodata .rodata.*) }
  .got.loc : { *(.got.loc) }
  .dynamic : { *(.dynamic) } :data :dynamic
  .got : { *(.got .got.*) } :data
  /* constructors and destructors, run by the program's own start-up code
     (no dynamic linker here): pointers, relocated like any other */
  .preinit_array : ALIGN(4) { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array)) PROVIDE_HIDDEN(__preinit_array_end = .); }
  .init_array : ALIGN(4) { PROVIDE_HIDDEN(__init_array_start = .); KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*))) KEEP(*(.init_array .ctors)) PROVIDE_HIDDEN(__init_array_end = .); }
  .fini_array : ALIGN(4) { PROVIDE_HIDDEN(__fini_array_start = .); KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*))) KEEP(*(.fini_array .dtors)) PROVIDE_HIDDEN(__fini_array_end = .); }
  .data : { *(.data .data.*) }
  .bss : { *(.bss .bss.* COMMON) }
  .xtensa.info 0 : { *(.xtensa.info) }   /* (the toolchain's notes, not loaded) */
  .xt.lit 0 : { *(.xt.lit .xt.lit.*) }
  .xt.insn 0 : { *(.xt.insn .xt.insn.*) }
  .xt.prop 0 : { *(.xt.prop .xt.prop.*) }
  /DISCARD/ : { *(.comment) *(.note.*) }
}

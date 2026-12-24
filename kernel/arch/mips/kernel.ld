/* Rainyday mips: the image, linked at KERNEL_VMA, in KSEG0. */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0x80100000;
    .text : { *(.head.text) . = ALIGN(16); vdso_code_start = .; *(.text.vdso) vdso_code_end = .; *(.text .text.*) } :text
    .rodata : { *(.rodata .rodata.*) } :text
    . = ALIGN(4096);
    __data_start = .;
    .data : { *(.data .data.*) *(.sdata .sdata.*) *(.got .got.*) . = ALIGN(4096); } :data
    __bss_start = .;
    .bss : { *(.bss.pages) *(.bss .bss.*) *(.sbss .sbss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.reginfo) *(.MIPS.*) *(.eh_frame*) *(.pdr) }
}

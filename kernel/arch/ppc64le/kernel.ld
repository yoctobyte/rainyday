/* Rainyday ppc64le: the image, linked where the direct map has it. QEMU loads
   the ELF file from 0x400000 on at the physical addresses in it (so those are
   from 0) and enters it at its first byte. */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0xC000000000400000;
    _start_image = .;
    .text : AT(ADDR(.text) - 0xC000000000400000) { *(.head.text) *(.text .text.*) } :text
    .rodata : AT(ADDR(.rodata) - 0xC000000000400000) {
        *(.rodata .rodata.*)
        . = ALIGN(0x200000);            /* (what is before: not writable, pt.h; no gap: QEMU puts the
                                           initramfs behind the segments' sizes, added up) */
    } :text
    _etext = .;
    .data : AT(ADDR(.data) - 0xC000000000400000) { __data_start = .; *(.data .data.*) *(.sdata .sdata.*) . = ALIGN(256); } :data
    .got : AT(ADDR(.got) - 0xC000000000400000) { *(.got .toc .got.*) . = ALIGN(4096); } :data
    __bss_start = .;
    .bss : AT(ADDR(.bss) - 0xC000000000400000) { *(.bss.pages) *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    _image_size = _end - _start_image;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}

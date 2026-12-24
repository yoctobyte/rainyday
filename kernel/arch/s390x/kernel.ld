/* Rainyday s390x: the image, linked in the direct map, loaded at the same
   addresses without DIRECT_MAP; entered at 0x10000, by which QEMU knows a
   kernel that has the parameter area. */
ENTRY(entry_physical)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    entry_physical = 0x10000;
    . = 0x0010000000010000;
    .text : AT(ADDR(.text) - 0x0010000000000000) { *(.head.text) *(.text .text.*) } :text
    . = ALIGN(4096);
    _etext = .;
    .rodata : AT(ADDR(.rodata) - 0x0010000000000000) { *(.rodata .rodata.*) } :text
    . = ALIGN(4096);
    __data_start = .;
    .data : AT(ADDR(.data) - 0x0010000000000000) { *(.data .data.*) *(.got .got.*) . = ALIGN(4096); } :data
    __bss_start = .;
    .bss : AT(ADDR(.bss) - 0x0010000000000000) { *(.bss.pages) *(.bss .bss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    _image_size = _end - _start;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}

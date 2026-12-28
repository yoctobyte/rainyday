/* Rainyday riscv64: the image, linked at KERNEL_VMA; objcopy -O binary makes
   the Image of it (its header is boot.S's first 64 bytes). */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0xFFFFFFFF80000000;
    .text : { *(.head.text) *(.text .text.*) } :text
    . = ALIGN(4096);
    _etext = .;
    .rodata : { *(.rodata .rodata.*) *(.srodata .srodata.*) } :text
    . = ALIGN(4096);
    __data_start = .;
    .data : { *(.data .data.*) *(.sdata .sdata.*) *(.got .got.*) . = ALIGN(4096); } :data
    __bss_start = .;
    .bss : { *(.bss.pages) *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    _image_size = _end - _start;
    _pe_entry = efi_entry - _start;     /* (boot.S's PE headers) */
    _pe_data = __data_start - _start;
    _pe_text_size = _pe_data - 0x1000;
    _pe_data_size = __bss_start - __data_start;
    _pe_data_all = _end - __data_start;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.riscv.attributes) }
}

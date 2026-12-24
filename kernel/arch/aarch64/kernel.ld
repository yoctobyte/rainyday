/* Rainyday aarch64: the image, linked at KERNEL_VMA; objcopy -O binary makes
   the Image of it (its header is boot.S's first 64 bytes). */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0xFFFFFFFF80000000;
    .text : { *(.head.text) *(.text .text.*) } :text
    . = ALIGN(4096);
    _etext = .;
    .rodata : { *(.rodata .rodata.*) } :text
    . = ALIGN(4096);
    __data_start = .;
    .data : { *(.data .data.*) *(.got .got.*) . = ALIGN(8192); } :data
    /* (8 KiB: what the .bss is aligned to (boot.S), so that __bss_start, the PE header's end
       of the file, is where arch.mk's truncate ends it) */
    __bss_start = .;
    .bss : { *(.bss.pages) *(.bss .bss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    _image_size = _end - _start;
    _pe_entry = efi_entry - _start;     /* (boot.S's PE headers) */
    _pe_data = __data_start - _start;
    _pe_text_size = _pe_data - 0x1000;
    _pe_data_size = __bss_start - __data_start;
    _pe_data_all = _end - __data_start;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.ARM.*) }
}

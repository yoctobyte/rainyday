/* Rainyday loongarch64: the image, linked at KERNEL_VMA; objcopy -O binary
   makes the Image of it (its header is boot.S's first 64 bytes). */
ENTRY(kernel_entry)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0x9000000000200000;
    .text : { *(.head.text) *(.text .text.*) } :text
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) *(.srodata .srodata.*) } :text
    . = ALIGN(4096);
    __data_start = .;
    .data : { *(.data .data.*) *(.sdata .sdata.*) *(.got .got.*) . = ALIGN(4096); } :data
    __bss_start = .;
    .bss : { *(.bss.pages) *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    _image_size = _end - _start;
    /* (QEMU loads the initramfs five times the file's size on, whatever the header says of the .bss: arch.mk pads it) */
    ASSERT(_image_size <= 5 * 0x200000, "arch.mk: pad the Image to more")
    _pe_entry = efi_entry - _start;     /* (boot.S's PE headers) */
    _pe_data = __data_start - _start;
    _pe_text_size = _pe_data - 0x1000;
    _pe_data_size = __bss_start - __data_start;
    _pe_data_all = _end - __data_start;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}

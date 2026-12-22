/* Rainyday aarch64: the image, linked at KERNEL_VMA; objcopy -O binary makes
   the Image of it (its header is boot.S's first 64 bytes). */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0xFFFFFFFF80000000;
    .text : { *(.head.text) *(.text .text.*) } :text
    .rodata : { *(.rodata .rodata.*) } :text
    . = ALIGN(4096);
    .data : { *(.data .data.*) *(.got .got.*) . = ALIGN(4096); } :data
    __bss_start = .;
    .bss : { *(.bss.pages) *(.bss .bss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    _image_size = _end - _start;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.ARM.*) }
}

/* Rainyday arm: the image, linked at KERNEL_VMA; objcopy -O binary makes the
   Image of it (boot.S's header first). */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0xFC000000;
    .text : { *(.head.text) . = ALIGN(16); vdso_code_start = .; *(.text.vdso) vdso_code_end = .; *(.text .text.*) } :text
    .rodata : { *(.rodata .rodata.*) } :text
    . = ALIGN(4096);
    __data_start = .;
    .data : { *(.data .data.*) *(.got .got.*) . = ALIGN(4096); } :data
    __bss_start = .;
    .bss : { *(.bss.pages) *(.bss .bss.*) *(COMMON) . = ALIGN(4096); } :data
    _end = .;
    _image_file = __bss_start - _start;
    ASSERT(_end - _start <= 0x02000000, "larger than IMAGE_MAX (asm/layout.h, boot.S's image_ptes)")
    /DISCARD/ : { *(.comment) *(.note*) *(.ARM.*) *(.eh_frame*) }
}

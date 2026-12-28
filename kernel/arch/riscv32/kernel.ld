/* Rainyday riscv32: the image, linked at KERNEL_VMA; objcopy -O binary makes
   the Image of it (boot.S's header first). */
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS
{
    . = 0xFC000000;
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
    ASSERT(_end - _start <= 0x02000000, "larger than IMAGE_MAX (asm/layout.h)")
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.riscv.attributes) }
}

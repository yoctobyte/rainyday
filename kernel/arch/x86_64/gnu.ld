/* Gibux x86-64, GNU ld (the reference toolchain). pxx --link does the same
   without a script: image at KERNEL_VMA + 1 MiB, .multiboot first, and the
   standard symbols __executable_start, _edata and _end. The loader copies
   the file flat from the multiboot header's addresses, so no AT() is needed. */
ENTRY(start32)

SECTIONS
{
    . = 0xFFFFFFFF80100000;
    __executable_start = .;
    .multiboot : { KEEP(*(.multiboot)) }
    .text      : { *(.text .text.*) }
    .rodata    : { *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data      : { *(.data .data.*) }
    _edata = .;
    .bss       : { *(.bss .bss.*) *(COMMON) }
    _end = .;
    /DISCARD/  : { *(.comment) *(.note*) *(.eh_frame*) }
}

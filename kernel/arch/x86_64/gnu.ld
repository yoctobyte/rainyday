/* Rainyday x86-64, GNU ld (the reference toolchain). pxx --link does the same
   without a script: image at KERNEL_VMA + 1 MiB, .multiboot first, and the
   standard symbols __executable_start, _edata and _end. A multiboot loader
   copies the file flat from the header's addresses; a PVH loader loads the
   segments at their physical addresses (AT: 1 MiB up) and finds the entry
   in the Xen note (a PT_NOTE). */
ENTRY(start32)

SECTIONS
{
    . = 0xFFFFFFFF80100000;
    __executable_start = .;
    .multiboot : AT(ADDR(.multiboot) - 0xFFFFFFFF80000000) { KEEP(*(.multiboot)) }
    .text      : AT(ADDR(.text) - 0xFFFFFFFF80000000) { *(.text .text.*) }
    .rodata    : AT(ADDR(.rodata) - 0xFFFFFFFF80000000) { *(.rodata .rodata.*) }
    .note.Xen  : AT(ADDR(.note.Xen) - 0xFFFFFFFF80000000) { KEEP(*(.note.Xen)) }
    . = ALIGN(4096);
    .data      : AT(ADDR(.data) - 0xFFFFFFFF80000000) { *(.data .data.*) }
    _edata = .;
    .bss       : AT(ADDR(.bss) - 0xFFFFFFFF80000000) { *(.bss .bss.*) *(COMMON) }
    _end = .;
    /DISCARD/  : { *(.comment) *(.note.GNU-stack) *(.note.gnu*) *(.eh_frame*) }
}

/* Rainyday i686, GNU ld: arch/x86_64/gnu.ld with other addresses:
   image at KERNEL_VMA + 1 MiB, .multiboot first, and the
   standard symbols __executable_start, _edata and _end. A multiboot loader
   copies the file flat from the header's addresses; a PVH loader loads the
   segments at their physical addresses (AT: 1 MiB up) and finds the entry
   in the Xen note (a PT_NOTE). */
ENTRY(start32)

SECTIONS
{
    . = 0xFC100000;
    __executable_start = .;
    .multiboot : AT(ADDR(.multiboot) - 0xFC000000) { KEEP(*(.multiboot)) }
    .text      : AT(ADDR(.text) - 0xFC000000) { . = ALIGN(16); vdso_code_start = .; *(.text.vdso) vdso_code_end = .; *(.text .text.*) }
    . = ALIGN(4096);
    _etext = .;
    .rodata    : AT(ADDR(.rodata) - 0xFC000000) { *(.rodata .rodata.*) }
    .note.Xen  : AT(ADDR(.note.Xen) - 0xFC000000) { KEEP(*(.note.Xen)) }
    . = ALIGN(4096);
    _data = .;                          /* (vm.c: read-only up to here, code up to _etext) */
    .data      : AT(ADDR(.data) - 0xFC000000) { *(.data .data.*) }
    _edata = .;
    .bss       : AT(ADDR(.bss) - 0xFC000000) { *(.bss .bss.*) *(COMMON) }
    _end = .;
    /DISCARD/  : { *(.comment) *(.note.GNU-stack) *(.note.gnu*) *(.eh_frame*) }
}

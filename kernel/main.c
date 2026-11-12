/* Gibux kernel entry. Rung 1: say hello over the console and stop. */
#include "console.h"
#include "arch/x86_64/io.h"

/* QEMU's isa-debug-exit device (-device isa-debug-exit,iobase=0xf4): writing
   v makes QEMU exit with status (v << 1) | 1, so a test can see success. */
#define QEMU_EXIT_PORT 0xF4

void kmain(void)
{
    console_init();
    console_write("Hello from Gibux.\n");
    outb(QEMU_EXIT_PORT, 0x10);   /* QEMU exits with 33 */
    cpu_halt();
}

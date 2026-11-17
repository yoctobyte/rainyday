/* Nilix x86-64: starting and stopping the machine, as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/trap.h"
#include "asm/fpu.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "irq.h"
#include "tsc.h"
#include "screen.h"
#include "apic.h"

/* QEMU's isa-debug-exit device (-device isa-debug-exit,iobase=0xf4): writing
   v makes QEMU exit with status (v << 1) | 1. */
#define QEMU_EXIT_PORT 0xF4

void machine_halt(int code)
{
    outb(QEMU_EXIT_PORT, (uint8_t)code);        /* (the tests' QEMU: exits there) */
    if (code == 0x10)
        acpi_poweroff();
    for (;;)
        cpu_halt();
}

void machine_restart(void)
{
    acpi_restart();
}

void arch_init_early(void)
{
    screen_init();                      /* the console on the screen, if the loader left one */
    if (screen_active())
        kprintf("Hello from Nilix, the nihilistic Linux-compatible kernel.\n");
    cpu_init();
}

void arch_init_clock(void)
{
    tsc_init();                         /* before the timer starts */
}

void arch_init_devices(void)
{
    irq_init();
    kbd_init();                         /* PS/2: input devices; typing into the screen's console */
    fpu_init();                         /* (the other CPUs copy its settings) */
    smp_start();                        /* the other CPUs: idle until there is work */
}

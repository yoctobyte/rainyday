/* Rainyday x86-64: starting and stopping the machine, as kmain asks. */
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
#include "efi.h"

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
        kprintf("Hello from the Rainyday Kernel.\n");
    if (efi_info.used)                  /* (the UEFI stub ran: efi.c) */
        kprintf("rainyday: UEFI: %u screen sizes offered, %s, the firmware's memory map (%d regions%s)\n",
                efi_info.nmodes, efi_info.edid_len ? "the monitor's EDID" : "no EDID",
                efi_info.nmmap, efi_info.map_truncated ? ", truncated" : "");
    if (efi_info.notes[0])
        kprintf("%s", efi_info.notes);
    cpu_init();
}

void arch_init_clock(void)
{
    tsc_init();                         /* before the timer starts */
}

/* nosmep, nosmap: those protections left off (ticket 0030) */
int arch_param(const char *w)
{
    return cpu_protect_param(w);
}

void arch_init_devices(void)
{
    cpu_protect();                      /* SMEP, SMAP (the other CPUs: as they come up) */
    irq_init();
    kbd_init();                         /* PS/2: input devices; typing into the screen's console */
    fpu_init();                         /* (the other CPUs copy its settings) */
    smp_start();                        /* the other CPUs: idle until there is work */
}

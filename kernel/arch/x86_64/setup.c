/* Rainyday x86-64: starting and stopping the machine, as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "sp5100_tco.h"
#include "itco.h"
#include "asm/io.h"
#include "asm/trap.h"
#include "asm/fpu.h"
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "irq.h"
#include "x86.h"
#include "tsc.h"
#include "../../dev/screen.h"
#include "apic.h"
#include "efi.h"

/* QEMU's isa-debug-exit device (-device isa-debug-exit,iobase=0xf4): writing
   v makes QEMU exit with status (v << 1) | 1. */
#define QEMU_EXIT_PORT 0xF4

/* a hypervisor says so (CPUID.1:ECX bit 31): the QEMU exit port may be
   there; on a real PC port 0xF4 is nobody's to write */
static int under_hypervisor(void)
{
    uint32_t r[4];
    cpuid(1, 0, r);
    return (r[2] >> 31) & 1;
}

void machine_halt(int code)
{
    if (code != 0x7F)
        sp5100_tco_stop(), itco_stop(); /* (halted on purpose: stays so; a panic's 0x7F leaves it to reset) */
    if (under_hypervisor())
        outb(QEMU_EXIT_PORT, (uint8_t)code);    /* (the tests' QEMU: exits there) */
    if (code == 0x10) {
        acpi_poweroff();
        kprintf("rainyday: the machine did not turn off: it is safe to turn it off now\n");
    }
    for (;;)
        cpu_halt();
}

void machine_restart(void)
{
    acpi_restart();
}

void machine_stop_others(void)
{
    smp_stop_others();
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
    {
        extern int pat_wc;              /* (cpu.c) */
        kprintf("rainyday: PAT: %s\n", pat_wc ? "write-combining for framebuffers" : "none: device memory mapped uncached");
    }
}

void arch_init_clock(void)
{
    tsc_init();                         /* before the timer starts */
}

/* nosmep, nosmap: those protections left off (ticket 0030) */
void arch_start_threads(void)
{
    sp5100_tco_init();                  /* (the chipset's watchdog, petted by a kernel thread) */
    itco_set_seconds(sp5100_tco_seconds());
    itco_init();                        /* (Intel's) */
}

int arch_param(const char *w)
{
    if (memcmp(w, "watchdog=", 9) == 0) {
        if (sp5100_tco_param(w + 9) < 0)
            kprintf("rainyday: cannot use '%s' (seconds, 10..600; 0: off)\n", w);
        return 1;
    }
    if (memcmp(w, "reboot=", 7) == 0) {
        if (acpi_reboot_param(w + 7) < 0)
            kprintf("rainyday: cannot use '%s' (acpi, kbd, pci or triple)\n", w);
        return 1;
    }
    return cpu_protect_param(w);
}

void arch_init_devices(void)
{
    cpu_protect();                      /* SMEP, SMAP (the other CPUs: as they come up) */
    vm_protect_image();                 /* the kernel's code not writable, its data not run (0194) */
    irq_init();
    kbd_init();                         /* PS/2: input devices; typing into the screen's console */
    fpu_init();                         /* (the other CPUs copy its settings) */
    smp_start();                        /* the other CPUs: idle until there is work */
}

/* ktest=NAME, x86-64's own */
int x86_ktest(const char *name)
{
    if (strcmp(name, "imagewx") == 0) {
        kprintf("ktest: imagewx %s\n", vm_image_wx_ok() ? "ok"
                : "FAILED (the kernel's code is writable, or its data or the direct map could be run)");
        return 1;
    }
    return 0;
}

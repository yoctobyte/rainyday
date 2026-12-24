/* Rainyday mips: what the loader said, and starting and stopping the machine,
   as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../common/common.h"
#include "mips.h"

volatile uint8_t *pci_io;               /* PCI's I/O ports (asm/io.h); 0: none */
uint64_t boot_dtb;

extern uint32_t boot_args[4];           /* boot.S: a0..a3 at entry */
extern uint8_t malta_dtb[], malta_ram[4];

void malta_off(void);
void malta_reset(void);

static char cmdline[1024];

static uint64_t number(const char *s)   /* 0x..., or decimal */
{
    uint64_t v = 0;
    unsigned base = s[0] == '0' && s[1] == 'x' ? 16 : 10;
    for (s += base == 16 ? 2 : 0; ; s++) {
        unsigned d = *s >= '0' && *s <= '9' ? (unsigned)(*s - '0') : base == 16 && (*s | 32) >= 'a' && (*s | 32) <= 'f' ?
                     (unsigned)((*s | 32) - 'a' + 10) : 99;
        if (d >= base)
            return v;
        v = v * base + d;
    }
}

/* a loader's pointer, if it is one: into KSEG0 */
static const char *text(uint32_t a)
{
    return a >= KSEG0 && a < KSEG1 ? (const char *)(unsigned long)a : 0;
}

/* before anything else (boot.S). YAMON's way, which U-Boot and QEMU take too:
   argc and argv, a list of names and values, the RAM below 256 MiB. "rd_start="
   and "rd_size=" in the command line are where the initramfs is */
void boot_firmware(void)
{
    if (boot_args[0] == 0xFFFFFFFEu) {
        boot_dtb = boot_args[1] - KSEG0;
        return;
    }
    const uint32_t *argv = (const uint32_t *)text(boot_args[1]), *env = (const uint32_t *)text(boot_args[2]);
    size_t len = 0;
    uint64_t rd = 0, ram = boot_args[3];
    for (uint32_t i = 1; argv && i < boot_args[0] && i < 64; i++) {
        const char *s = text(argv[i]);
        while (s && *s) {               /* a word at a time */
            size_t n = 0;
            while (s[n] && s[n] != ' ')
                n++;
            if (strncmp(s, "rd_start=", 9) == 0)
                rd = number(s + 9);
            else if (strncmp(s, "rd_size=", 8) == 0)
                boot_beside.initrd_size = number(s + 8);
            else if (n && len + n + 2 < sizeof cmdline) {
                memcpy(cmdline + len, s, n);
                len += n;
                cmdline[len++] = ' ';
            }
            s += n;
            while (*s == ' ')
                s++;
        }
    }
    while (len && cmdline[len - 1] == ' ')
        cmdline[--len] = 0;
    for (int i = 0; env && env[i] && i < 128; i += 2) {
        const char *name = text(env[i]), *value = text(env[i + 1]);
        if (name && value && strcmp(name, "memsize") == 0)
            ram = number(value);
    }
    boot_beside.cmdline = cmdline;
    boot_beside.initrd = (uint32_t)rd - KSEG0;
    if (ram < 8u << 20 || ram > 256u << 20)     /* (what is above 256 MiB lies past the devices: not used) */
        ram = ram > 256u << 20 ? 256u << 20 : 64u << 20;
    for (int i = 0; i < 4; i++)
        malta_ram[i] = (uint8_t)(ram >> (24 - 8 * i));
    boot_dtb = (uint32_t)(unsigned long)malta_dtb - KSEG0;
}

void machine_halt(int code)
{
    if (code == 0x10 || code == 0x11) {         /* asked to, or init ended (tests: QEMU ends) */
        malta_off();
        kprintf("rainyday: the machine did not turn off: it is safe to turn it off now\n");
    }
    for (;;)
        cpu_halt();
}

void machine_restart(void) { malta_reset(); }
void machine_stop_others(void) { }

void arch_init_early(void)
{
    cpus[0].online = 1;
    int l;
    const char *model = fdt_prop(0, "model", &l);
    cpu_init();
    kprintf("rainyday: %s; big-endian, %s\n", model ? model : "an unnamed machine", fpu_there ? "with an FPU" : "no FPU");
    boot_screen();
}

int arch_param(const char *w)
{
    return !strcmp(w, "nofpu") || !strncmp(w, "cachecolours=", 13);     /* (cpu.c, vm.c) */
}

void arch_init_devices(void)
{
    cps_init();
    if (malta_irq_init() < 0) {
        kprintf("rainyday: no interrupt controller this knows (an i8259)\n");
        machine_halt(0x11);
    }
    console_irq_enable();
    timer_cpu_init();
    smp_start();                        /* the other CPUs: idle until there is work */
}

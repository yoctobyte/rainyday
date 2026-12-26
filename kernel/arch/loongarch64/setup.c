/* Rainyday loongarch64: starting and stopping the machine, as kmain asks. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../common/common.h"
#include "loongarch.h"

volatile uint8_t *pci_io;               /* PCI's I/O ports (asm/io.h); 0: none */

/* The loader's EFI system table names tables by GUID: the device tree, and
   the initramfs as Linux has it ({ base, size }). Addresses are physical,
   or in the cached window. */
extern uint64_t boot_args[2];           /* boot.S: the command line, the system table */
#define PHYS(a) ((a) & 0x0000FFFFFFFFFFFFUL)
static const uint8_t guid_tree[16] = { 0xd5, 0x21, 0xb6, 0xb1, 0x9c, 0xf1, 0xa5, 0x41,
                                       0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0 };
static const uint8_t guid_initrd[16] = { 0x27, 0xe4, 0x68, 0x55, 0xfc, 0x68, 0x3d, 0x4f,
                                         0xac, 0x74, 0xca, 0x55, 0x52, 0x31, 0xcc, 0x68 };

void boot_tables(void)
{
    /* below the image: what the loader left, and the code the other cores wait in */
    boot_beside.keep_lo = 0;
    boot_beside.keep_hi = kernel_delta;
    if (!boot_args[1])
        return;
    boot_beside.cmdline = P2V(PHYS(boot_args[0]));      /* (at 0 with QEMU: no sign that there is none) */
    const uint8_t *st = P2V(PHYS(boot_args[1]));
    uint64_t n = *(const uint64_t *)(st + 104), at = PHYS(*(const uint64_t *)(st + 112));
    for (uint64_t i = 0; i < n && i < 64; i++) {
        const uint8_t *t = (const uint8_t *)P2V(at) + i * 24;
        uint64_t p = PHYS(*(const uint64_t *)(t + 16));
        if (memcmp(t, guid_tree, 16) == 0) {
            boot_dtb = p;
        } else if (memcmp(t, guid_initrd, 16) == 0) {
            const uint64_t *r = P2V(p);
            boot_beside.initrd = PHYS(r[0]);
            boot_beside.initrd_size = r[1];
        }
    }
}

/* "syscon-poweroff", "syscon-reboot": a value for a register of another node */
static struct knob { volatile uint8_t *r; uint32_t value, width; } off_knob, reset_knob;

static void find_knob(const char *what, struct knob *k)
{
    uint64_t a, len;
    int n = fdt_find(0, what), map = n < 0 ? -1 : fdt_phandle(fdt_u32(n, "regmap", 0));
    uint32_t at = n < 0 ? 0 : fdt_u32(n, "offset", 0);
    if (map < 0 || fdt_reg(map, 0, &a, &len) < 0 || at >= len)
        return;
    k->value = fdt_u32(n, "value", 0);
    k->width = fdt_u32(map, "reg-io-width", 4);
    volatile uint8_t *r = ioremap(a, len);
    k->r = r ? r + at : 0;
}

static void turn(const struct knob *k)
{
    if (!k->r)
        return;
    if (k->width == 1)
        writeb((uint8_t)k->value, k->r);
    else
        writel(k->value, k->r);
}

int machine_can_off(void) { return off_knob.r != 0; }

void machine_off(void)
{
    if (acpi_s5_type >= 0)              /* (the DSDT's word: SLP_TYP, SLP_EN) */
        off_knob.value = (uint32_t)acpi_s5_type << 2 | 1 << 5;
    turn(&off_knob);
}

void machine_halt(int code)
{
    if (code == 0x10) {                 /* shut down (after a panic the machine stays, to be read) */
        machine_off();
        kprintf("rainyday: the machine did not turn off: it is safe to turn it off now\n");
    }
    for (;;)
        cpu_halt();
}

void machine_restart(void)
{
    turn(&reset_knob);
}

void machine_stop_others(void)
{
    smp_stop_others();
}

void arch_init_early(void)
{
    cpus[0].online = 1;
    cpus[0].id = csr_read(CSR_CPUID) & 0x1FF;
    int l;
    const char *model = fdt_prop(0, "model", &l);
    if (!model)
        model = fdt_prop(0, "compatible", &l);
    kprintf("rainyday: %s; device tree: %u bytes\n", model ? model : "an unnamed machine", fdt_size());
    cpuinfo_init();
    cpu_init();
    boot_screen();
    find_knob("syscon-poweroff", &off_knob);
    find_knob("syscon-reboot", &reset_knob);
}

int arch_param(const char *w)
{
    (void)w;
    return 0;
}

void arch_init_devices(void)
{
    if (eiointc_init() < 0) {
        kprintf("rainyday: no interrupt controllers this knows (EIOINTC, PCH-PIC)\n");
        machine_halt(0x11);
    }
    console_irq_enable();
    timer_cpu_init();
    smp_start();                        /* the other CPUs: idle until there is work */
    virtio_mmio_scan();
}

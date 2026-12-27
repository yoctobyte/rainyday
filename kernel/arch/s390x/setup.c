/* Rainyday s390x: starting and stopping the machine, as kmain asks. There is no
   device tree: the loader fills in the parameter area (boot.S), the
   service processor tells the memory. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/io.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../multiboot.h"
#include "../../kprintf.h"
#include "../../console.h"
#include "../../lib/string.h"
#include "s390.h"

struct bootinfo boot;
uint64_t boot_dtb;                      /* (no tree, and nothing beside one: arch/common/hibernate.c asks) */
struct boot_beside boot_beside;
extern uint64_t boot_params[];          /* boot.S: +8 the initrd, +16 its size, +0x80 the command line */

int boot_read(uint32_t magic, uint64_t info)
{
    (void)magic; (void)info;
    uint64_t bytes;
    memset(&boot, 0, sizeof boot);
    sclp_memory(&bytes);
    if (!bytes)
        return -1;
    boot.mmap[0] = (struct boot_region){ 0, bytes, 1 };
    boot.nmmap = 1;
    const char *args = (const char *)boot_params + 0x80;
    for (int i = 0; args[i] && i < (int)sizeof boot.cmdline - 1; i++)
        boot.cmdline[i] = args[i];
    if (boot_params[2]) {
        boot.mods[0].start = boot_params[1];
        boot.mods[0].end = boot_params[1] + boot_params[2];
        boot.nmods = 1;
    }
    vm_map_ram();
    return 0;
}

int boot_ram(uint64_t pa, uint64_t len)
{
    for (int i = 0; i < boot.nmmap; i++) {
        const struct boot_region *r = &boot.mmap[i];
        if (r->type == 1 && pa >= r->addr && pa + len <= r->addr + r->len)
            return 1;
    }
    return 0;
}

/* a wait with everything masked: the hypervisor sees that nothing will come,
   and by its address why: 0xFFF is an orderly end to QEMU and z/VM,
   another a crash (a panic's) */
void machine_halt(int code)
{
    static const uint64_t off[2] = { PSW_KERNEL | PSW_WAIT, 0xFFF };
    sclp_flush();
    if (code != 0x7F)
        __asm__ volatile ("lpswe %0" : : "Q"(off) : "cc", "memory");
    for (;;)
        cpu_halt();
}

void machine_restart(void)              /* clear, and load again as at the start */
{
    register uint64_t none __asm__("0") = 0, how __asm__("1") = 3;
    sclp_flush();
    __asm__ volatile ("diag %0, %1, 0x308" : "+d"(none), "+d"(how) : : "cc", "memory");
}

void machine_stop_others(void)
{
    smp_stop_others();
}

void arch_init_early(void)
{
    cpus[0].online = 1;
    cpuinfo_init();
    cpu_init();
}

int arch_ktest(const char *name)
{
    if (strcmp(name, "imagewx") != 0)
        return 0;
    kprintf("ktest: imagewx %s\n", vm_image_wx_ok() ? "ok" : "FAILED (the kernel's code is writable, or its data could be run)");
    return 1;
}

void arch_init_devices(void)
{
    console_irq_enable();
    timer_cpu_init();
    smp_start();                        /* the other CPUs: idle until there is work */
}

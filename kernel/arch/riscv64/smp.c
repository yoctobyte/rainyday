/* Rainyday riscv64: starting the other CPUs and their messages, both by the
   firmware (SBI HSM, IPI). The rest is arch/common/smp.c. */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "riscv.h"

struct cpu_entry cpu_entries[MAXCPU] __attribute__((aligned(64)));
_Static_assert(sizeof(struct cpu_entry) == 64 && __builtin_offsetof(struct cpu_entry, index) == 2 * REGBYTES, "boot.S, entry.S");

extern char secondary_start[];          /* boot.S */
extern uint64_t boot_hart;
uint64_t secondary_stack;

void ipi_send(int cpu, int what)
{
    (void)what;                         /* (the receiver looks at what is asked of it) */
    fence();
    sbi(SBI_IPI, 0, 1, (reg_t)cpus[cpu].hart, 0, 0);
}

void secondary_main(void);
void secondary_main(void)
{
    __asm__ volatile ("fence.i");
    smp_unparked();
    cpu_init();
    vm_switch(vm_kernel_pml4());
    smp_joined();
}

void smp_start(void)
{
    cpus[0].hart = boot_hart;
    int next = 1, bus = fdt_path("/cpus");
    for (int n = fdt_next(0); bus >= 0 && n >= 0 && next < MAXCPU; n = fdt_next(n)) {
        int l;
        const char *type = fdt_prop(n, "device_type", &l);
        const void *reg = fdt_prop(n, "reg", &l);
        /* (without an MMU: a monitor's hart, not for a system) */
        if (!type || strcmp(type, "cpu") != 0 || !reg || fdt_parent(n) != bus || !fdt_is(n, "riscv") ||
            !fdt_prop(n, "mmu-type", 0))
            continue;
        uint64_t hart = fdt_cells(reg, l >= 8 ? 2 : 1);
        if (hart == boot_hart)
            continue;
        secondary_stack = smp_stack();
        if (!secondary_stack)
            break;
        cpus[next].hart = hart;
        fence();
        long r = sbi(SBI_HSM, 0, (reg_t)hart, (reg_t)image_phys(secondary_start), (reg_t)next, 0);
        if (r != 0) {
            kprintf("rainyday: hart %llu did not start (SBI: %ld)\n", (unsigned long long)hart, r);
            continue;                   /* (its stack is lost: rare) */
        }
        if (smp_wait_for(next) < 0) {
            kprintf("rainyday: hart %llu did not come up\n", (unsigned long long)hart);
            break;                      /* (its stack and number stay its own) */
        }
        next++;
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

/* Rainyday aarch64: starting the other CPUs (PSCI). The rest is
   arch/common/smp.c. */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "arm64.h"

extern char secondary_start[];          /* boot.S */
uint64_t secondary_stack;

void secondary_main(void);
void secondary_main(void)
{
    cpu_init();
    vm_leave_idmap();
    gic_cpu_init();
    smp_joined();
}

void smp_start(void)
{
    uint64_t me = read_sysreg(mpidr_el1) & 0xFF00FFFFFFUL;
    cpus[0].mpidr = me;
    int next = 1, bus = fdt_path("/cpus");
    for (int n = fdt_next(0); bus >= 0 && n >= 0 && next < MAXCPU; n = fdt_next(n)) {
        int l;
        const char *type = fdt_prop(n, "device_type", &l), *how;
        const void *reg = fdt_prop(n, "reg", &l);
        if (!type || strcmp(type, "cpu") != 0 || !reg || fdt_parent(n) != bus)
            continue;
        uint64_t id = fdt_cells(reg, l >= 8 ? 2 : 1);
        if (id == me)
            continue;
        how = fdt_prop(n, "enable-method", &l);
        if (!how || strcmp(how, "psci") != 0) {
            kprintf("rainyday: CPU %#llx: started by \"%s\", which this cannot\n", (unsigned long long)id, how ? how : "?");
            continue;
        }
        secondary_stack = smp_stack();
        if (!secondary_stack)
            break;
        cpus[next].mpidr = id;
        dsb_sy();
        long r = psci(PSCI_CPU_ON, id, image_phys(secondary_start), (uint64_t)next);
        if (r != 0) {
            kprintf("rainyday: CPU %#llx did not start (PSCI: %ld)\n", (unsigned long long)id, r);
            continue;                   /* (its stack is lost: rare) */
        }
        if (smp_wait_for(next) < 0) {
            kprintf("rainyday: CPU %#llx did not come up\n", (unsigned long long)id);
            break;                      /* (its stack and number stay its own) */
        }
        next++;
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

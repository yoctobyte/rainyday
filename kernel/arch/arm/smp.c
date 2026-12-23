/* Rainyday arm: the CPUs. One for now: the portable code reads some 64-bit
   counters without the big lock, which on 32 bits can catch half of an
   update once a second CPU runs (ticket 0167). The rest is
   arch/common/smp.c. */
#include <stdint.h>
#include "asm/smp.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "arm.h"

void smp_start(void)
{
    cpus[0].mpidr = read_cp(0, c0, c0, 5) & 0xFFFFFF;
    int have = 0, bus = fdt_path("/cpus"), l;
    for (int n = fdt_next(0); bus >= 0 && n >= 0; n = fdt_next(n)) {
        const char *type = fdt_prop(n, "device_type", &l);
        have += type && strcmp(type, "cpu") == 0 && fdt_parent(n) == bus;
    }
    kprintf("rainyday: 1 CPU online%s\n", have > 1 ? " (this port does not start the others yet)" : "");
}

/* Rainyday ppc64le: starting the other CPUs (RTAS). Their messages are
   xics.c's; the rest is arch/common/smp.c. */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "ppc64.h"

/* (not in the .bss: boot.S writes the first before it clears that) */
struct cpu_entry cpu_entries[MAXCPU] __attribute__((aligned(128), section(".data")));
_Static_assert(sizeof(struct cpu_entry) == 128 && __builtin_offsetof(struct cpu_entry, index) == 16 &&
               __builtin_offsetof(struct cpu_entry, handler) == 24 && __builtin_offsetof(struct cpu_entry, l1d_flush) == 72, "boot.S, entry.S");

extern char secondary_start[];          /* boot.S */
uint64_t secondary_stack;

void ipi_handle(void)
{
    smp_ipi(IPI_FLUSH);
    smp_ipi(IPI_STOP);
}

void secondary_main(void);
void secondary_main(void)
{
    smp_unparked();
    cpu_init();
    mmu_cpu_init();
    xics_cpu_init();
    smp_joined();
}

/* the i-th CPU of the tree (a node may be a core of several); its number, -1: no more */
static int64_t cpu_id(int i)
{
    int l;
    for (int n = fdt_next(0); n >= 0; n = fdt_next(n)) {
        const char *type = fdt_prop(n, "device_type", &l);
        if (!type || strcmp(type, "cpu") != 0)
            continue;
        const uint8_t *ids = fdt_prop(n, "ibm,ppc-interrupt-server#s", &l);
        if (!ids && (ids = fdt_prop(n, "reg", &l)))
            l = 4;
        if (!ids)
            continue;
        if (i < l / 4)
            return (int64_t)fdt_cells(ids + i * 4, 1);
        i -= l / 4;
    }
    return -1;
}

void smp_start(void)
{
    int next = 1, start = rtas_token("start-cpu");
    int64_t id;
    for (int i = 0; next < MAXCPU && (id = cpu_id(i)) >= 0; i++) {
        if ((uint64_t)id == cpus[0].id)
            continue;
        secondary_stack = smp_stack();
        if (!secondary_stack)
            break;
        cpus[next].id = (uint64_t)id;
        if (rtas_call(start, 3, 1, 0, (uint32_t)id, (uint32_t)image_phys(secondary_start), (uint32_t)next) != 0 ||
            smp_wait_for(next) < 0) {
            kprintf("rainyday: CPU %lld did not come up\n", (long long)id);
            break;                      /* (its stack and number stay its own) */
        }
        next++;
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

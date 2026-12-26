/* Rainyday loongarch64: starting the other CPUs and their messages, both by
   each core's IOCSR registers. The rest is arch/common/smp.c. */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "loongarch.h"

struct cpu_entry cpu_entries[MAXCPU] __attribute__((aligned(64)));
_Static_assert(sizeof(struct cpu_entry) == 64 && __builtin_offsetof(struct cpu_entry, index) == 16, "boot.S, entry.S");

extern char secondary_start[];          /* boot.S */
uint64_t secondary_stack, secondary_index;

static void send(uint64_t id, uint32_t action)
{
    iocsr_write(IOCSR_IPI_SEND, 1u << 31 | (uint32_t)id << 16 | action);
}

void ipi_send(int cpu, int what)
{
    (void)what;                         /* (the receiver looks at what is asked of it) */
    send(cpus[cpu].id, 1);
}

void ipi_handle(void)
{
    iocsr_write(IOCSR_IPI_CLEAR, iocsr_read(IOCSR_IPI_STATUS));
    __asm__ volatile ("dbar 0" : : : "memory");
    smp_ipi(IPI_FLUSH);
    smp_ipi(IPI_STOP);
}

void secondary_main(void);
void secondary_main(void)
{
    smp_unparked();
    cpu_init();
    vm_switch(vm_kernel_pml4());
    smp_joined();
}

/* a core in its firmware waits for a message, then goes to the address in
   its mailbox 0 (written a half at a time, the upper first) */
void core_wake(uint64_t id, uint64_t entry)
{
    uint64_t to = 1UL << 31 | id << 16;
    iocsr_write64(IOCSR_MBUF_SEND, (entry >> 32) << 32 | to | 1 << 2);
    iocsr_write64(IOCSR_MBUF_SEND, entry << 32 | to | 0 << 2);
    send(id, 0);
}

void smp_start(void)
{
    int next = 1, bus = fdt_path("/cpus");
    for (int n = fdt_next(0); bus >= 0 && n >= 0 && next < MAXCPU; n = fdt_next(n)) {
        int l;
        const char *type = fdt_prop(n, "device_type", &l);
        const void *reg = fdt_prop(n, "reg", &l);
        if (!type || strcmp(type, "cpu") != 0 || !reg || fdt_parent(n) != bus)
            continue;
        uint64_t id = fdt_cells(reg, l >= 8 ? 2 : 1);
        if (id == cpus[0].id)
            continue;
        secondary_stack = smp_stack();
        if (!secondary_stack)
            break;
        secondary_index = (uint64_t)next;
        cpus[next].id = id;
        core_wake(id, image_phys(secondary_start));
        if (smp_wait_for(next) < 0) {
            kprintf("rainyday: core %llu did not come up\n", (unsigned long long)id);
            break;                      /* (its stack and number stay its own) */
        }
        next++;
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

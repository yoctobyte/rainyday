/* Rainyday s390x: starting the other CPUs and their messages, by SIGP. Each has
   a prefix area of its own (asm/smp.h), which it sees at real address 0. The
   rest is arch/common/smp.c. */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "s390.h"

#define SIGP_SENSE      1
#define SIGP_EMERGENCY  3
#define SIGP_STOP       5
#define SIGP_RESTART    6
#define SIGP_SET_PREFIX 13

#define STOPPED 0x40                    /* in SENSE's status */
static uint32_t status;                 /* the last sigp's, if it returned 1 */
static int sigp(uint64_t cpu, uint64_t order, uint64_t param)   /* 0 done, 1 its status, 2 busy, 3 no such CPU */
{
    register uint64_t p __asm__("1") = param;
    int cc;
    __asm__ volatile ("sigp %1, %2, 0(%3)\n\tipm %0\n\tsrl %0, 28" : "=d"(cc), "+d"(p) : "d"(cpu), "a"(order) : "cc", "memory");
    if (cc == 1)
        status = (uint32_t)p;
    return cc;
}

void ipi_send(int cpu, int what)
{
    (void)what;                         /* (the receiver looks at what is asked of it) */
    while (sigp(cpus[cpu].id, SIGP_EMERGENCY, 0) == 2)
        ;
}

void smp_message(uint32_t code)
{
    (void)code;
    smp_ipi(IPI_FLUSH);
    smp_ipi(IPI_STOP);
}

void secondary_main(void);
void secondary_main(void)
{
    smp_unparked();
    vm_switch(vm_kernel_pml4());
    smp_joined();
}

void lowcore_fill(struct lowcore *lc, uint64_t index);

uint64_t secondary_stack;
static uint64_t prefix[MAXCPU];         /* each one's prefix area; 0: CPU 0's */

/* a stopped CPU, at secondary_start on secondary_stack: 0 */
static int start(int cpu)
{
    struct lowcore *lc = P2V(prefix[cpu]);
    lc->ksp = secondary_stack;
    __asm__ volatile ("bcr 14, %%r0" : : : "memory");
    int r = sigp(cpus[cpu].id, SIGP_SET_PREFIX, prefix[cpu]);
    return r ? r : sigp(cpus[cpu].id, SIGP_RESTART, 0);
}

/* hibernation (arch/common/hibernate.c) */
long hib_cpu_on(int cpu) { return start(cpu); }
void hib_cpu_off(void) { sigp(cpus[cpu_index()].id, SIGP_STOP, 0); }
int hib_cpu_is_off(int cpu) { return sigp(cpus[cpu].id, SIGP_SENSE, 0) == 1 && (status & STOPPED); }

void smp_start(void)
{
    uint16_t me;
    __asm__ volatile ("stap %0" : "=Q"(me));
    cpus[0].id = me;
    int next = 1;
    for (uint64_t id = 0; id < 64 && next < MAXCPU; id++) {
        if (id == me || sigp(id, SIGP_SENSE, 0) == 3)
            continue;
        uint64_t stack = smp_stack(), page = frames_alloc_contig(2, 8192);
        if (!stack || !page || page >> 31)      /* (a prefix is below 2 GiB) */
            break;
        struct lowcore *lc = P2V(page);
        lowcore_fill(lc, (uint64_t)next);
        /* (the C code gave its symbols' places in the direct map already) */
        lc->restart_new[1] = image_phys((void *)(lc->restart_new[1] | DIRECT_MAP));
        cpus[next].id = id;
        prefix[next] = page;
        secondary_stack = stack;
        if (start(next) || smp_wait_for(next) < 0) {
            kprintf("rainyday: CPU %llu did not come up\n", (unsigned long long)id);
            break;                      /* (its stack and page stay its own) */
        }
        next++;
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

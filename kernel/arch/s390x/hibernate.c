/* Rainyday s390x: hibernation's own part (the rest: arch/common/hibernate.c,
   hibimage.c). A CPU is stopped by itself, by SIGP, and started again as at
   boot (smp.c).

   The next boot, once it has read the image, copies the last pages over
   from hib_stub, one page of code outside the image, without translation.
   Among them is page 0, CPU 0's own: nothing may interrupt then. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../lib/string.h"
#include "s390.h"

extern char hib_stub[], hib_stub_end[];

void hib_cpu_keep(struct hib_cpu *c) { c->ksp = THIS_LOWCORE->ksp; }
void hib_cpu_set(const struct hib_cpu *c) { THIS_LOWCORE->ksp = c->ksp; }
void hib_cpu_start(void) { vm_switch(vm_kernel_pml4()); }

int hib_firmware(void) { return 1; }
void hib_power_off(void) { machine_halt(0x10); }

/* (there is no controller; the devices are quiet) */
int hib_irqs_suspend(void) { return 0; }
void hib_irqs_resume(void) { }

/* ---- the last step ---- */

static uint64_t stub;

int arch_hib_prepare(void)
{
    if (!(stub = frame_alloc()))
        return -1;
    memcpy(P2V(stub), hib_stub, (size_t)(hib_stub_end - hib_stub));
    return 0;
}

void arch_hib_go(struct hib_node *list)
{
    uint64_t real[2] = { PSW_64, stub };
    hib_quiet();
    register uint64_t r2 __asm__("2") = list ? (uint64_t)list - DIRECT_MAP : 0, r3 __asm__("3") = DIRECT_MAP;
    register uint64_t r4 __asm__("4") = hib_stack(0) - FRAME, r5 __asm__("5") = (uint64_t)hib_wake;
    __asm__ volatile ("lpswe %0" : : "Q"(real), "d"(r2), "d"(r3), "d"(r4), "d"(r5) : "cc", "memory");
    __builtin_unreachable();
}

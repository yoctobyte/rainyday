/* Rainyday armv6: hibernation's own part (the rest: arch/common/hibernate.c,
   hibimage.c). One CPU; the chip's watchdog turns it off.

   The next boot, once it has read the image, copies the last pages over
   from hib_stub, one page of code outside the image, in the direct map.
   Nothing there may be run, but the kernel's domain made a manager's (its
   accesses are not checked) the CPU does. The tables are the kernel's, and
   among what is copied: their entries for the direct map are the same in
   both, it is the same kernel on the same machine. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../arm/arm.h"
#include "bcm2835.h"

extern char hib_stub[], hib_stub_end[], hib_woken[];         /* hibstub.S */
uint64_t secondary_stack;

void hib_cpu_keep(struct hib_cpu *c) { (void)c; }
void hib_cpu_set(const struct hib_cpu *c) { (void)c; }

/* (no others) */
void hib_cpu_start(void) { }
void hib_cpu_off(void) { }
int hib_cpu_is_off(int cpu) { (void)cpu; return 1; }
long hib_cpu_on(int cpu) { (void)cpu; return -1; }

int hib_firmware(void) { return fdt_find(0, "brcm,bcm2835-pm") >= 0 || fdt_find(0, "brcm,bcm2835-pm-wdt") >= 0; }
void hib_power_off(void) { bcm2835_reset(1); }

int hib_irqs_suspend(void)
{
    bcm2835_irqs_off();
    return 0;
}

void hib_irqs_resume(void) { bcm2835_irqs_on(); }

/* ---- the last step ---- */

static uint64_t stub;

int arch_hib_prepare(void)
{
    if (!(stub = frame_alloc()))
        return -1;
    memcpy(P2V(stub), hib_stub, (size_t)(hib_stub_end - hib_stub));
    sync_code(stub, PAGE_SIZE);
    return 0;
}

void arch_hib_go(struct hib_node *list)
{
    hib_quiet();
    vm_switch(vm_kernel_pml4());
    register uint32_t r0 __asm__("r0") = (uint32_t)(unsigned long)list, r1 __asm__("r1") = (uint32_t)hib_stack(0);
    register uint32_t r2 __asm__("r2") = (uint32_t)(unsigned long)hib_woken;
    write_cp(3, 0, c3, c0, 0);          /* DACR: domain 0 a manager's */
    isb();
    __asm__ volatile ("bx %0" : : "r"((uint32_t)(unsigned long)P2V(stub)), "r"(r0), "r"(r1), "r"(r2) : "memory");
    __builtin_unreachable();
}

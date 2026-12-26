/* Rainyday loongarch64: hibernation's own part (the rest:
   arch/common/hibernate.c, hibimage.c). Nothing here turns a core off: the
   others wait in hib_wait, for the message by which one leaves its firmware
   too. So wake_others need not know which of the two a core is in.

   The kernel is always at the same place and runs by the window, without
   page tables: the next boot copies the last pages over from the code it is
   (hib_stub), and is the image's kernel then. */
#include <stdint.h>
#include "asm/setup.h"
#include "asm/smp.h"
#include "asm/io.h"
#include "asm/trap.h"
#include "asm/hib.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../hibimage.h"
#include "loongarch.h"

extern char secondary_start[];          /* boot.S */
extern uint64_t secondary_index;        /* smp.c */
void hib_stub(struct hib_node *list, uint64_t stack, void (*to)(void)) __attribute__((noreturn));       /* hibstub.S */
void hib_wait(int *flag) __attribute__((noreturn));

static int waiting[MAXCPU];

void hib_cpu_keep(struct hib_cpu *c) { (void)c; }
void hib_cpu_set(const struct hib_cpu *c) { (void)c; cpu_init(); }
void hib_cpu_start(void) { cpu_init(); }

void hib_cpu_off(void)
{
    csr_write(CSR_TCFG, 0);
    csr_write(CSR_ECFG, 0);
    vm_switch(vm_kernel_pml4());
    hib_wait(&waiting[cpu_index()]);
}

int hib_cpu_is_off(int cpu) { return __atomic_load_n(&waiting[cpu], __ATOMIC_SEQ_CST); }

long hib_cpu_on(int cpu)
{
    waiting[cpu] = 0;
    secondary_index = (uint64_t)cpu;
    core_wake(cpus[cpu].id, image_phys(secondary_start));
    return 0;
}

int hib_firmware(void) { return machine_can_off(); }

void hib_power_off(void)
{
    machine_off();
    for (uint64_t until = clock_ns() + 2000000000ULL; clock_ns() < until; )
        cpu_relax();
}

int hib_irqs_suspend(void)
{
    eiointc_suspend();
    return 0;
}

void hib_irqs_resume(void) { eiointc_resume(); }

int arch_hib_prepare(void) { return 0; }

void arch_hib_go(struct hib_node *list)
{
    hib_quiet();
    vm_switch(vm_kernel_pml4());
    csr_write(CSR_TCFG, 0);
    hib_stub(list, hib_stack(0), hib_wake);
}

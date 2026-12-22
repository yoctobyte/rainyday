/* Rainyday aarch64: starting the other CPUs (PSCI), the big kernel lock,
   the CPUs' messages. As arch/x86_64/smp.c, without the TLB shootdowns. */
#include <stdint.h>
#include "asm/smp.h"
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/io.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../proc.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "arm64.h"

struct cpu cpus[MAXCPU];
int ncpu = 1;

static volatile int stopping;

static void stopped(void)
{
    cpus[cpu_index()].online = 0;
    dsb_sy();
    for (;;)
        cpu_halt();
}

/* ---- the big kernel lock ---- */

static int bkl_word;                    /* 0 free, 1 taken */
static int bkl_owner = -1;              /* the CPU holding it */

/* another CPU frees the page tables this one was last on: done here too,
   as a waiter may hold the lock */
static void leave(struct cpu *c)
{
    if (!c->flush)
        return;
    vm_switch(vm_kernel_pml4());
    __atomic_store_n(&c->flush, 0, __ATOMIC_RELEASE);
}

static int bkl_waiters;                 /* CPUs spinning in bkl_lock (bkl_handover's cue) */

void bkl_lock(void)
{
    int me = cpu_index();
    if (__atomic_exchange_n(&bkl_word, 1, __ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&bkl_waiters, 1, __ATOMIC_RELAXED);
        do {
            while (__atomic_load_n(&bkl_word, __ATOMIC_RELAXED)) {
                leave(&cpus[me]);
                if (stopping)
                    stopped();
                cpu_relax();
            }
        } while (__atomic_exchange_n(&bkl_word, 1, __ATOMIC_ACQUIRE));
        __atomic_sub_fetch(&bkl_waiters, 1, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&bkl_owner, me, __ATOMIC_RELAXED);
}

/* (yield) the lock to a CPU that waits for it, if one does: as x86's (ticket 0170) */
void bkl_handover(void)
{
    static uint64_t since[MAXCPU];      /* each CPU's last handover (or the first look) */
    int me = cpu_index();
    uint64_t now = clock_ns();
    if (!__atomic_load_n(&bkl_waiters, __ATOMIC_RELAXED)) {
        since[me] = now;
        return;
    }
    /* away from the lock for an eighth of the time it was held since the
       last handover (20 us .. 1 ms): with one lock, letting a waiter in
       for one call is not a share of the CPU */
    uint64_t held = now - since[me], give = held / 8;
    give = give < 20000 ? 20000 : give > 1000000 ? 1000000 : give;
    bkl_unlock();
    while (clock_ns() - now < give) {
        leave(&cpus[me]);
        if (stopping)
            stopped();
        cpu_relax();
    }
    bkl_lock();
    since[me] = clock_ns();
}

void bkl_unlock(void)
{
    __atomic_store_n(&bkl_owner, -1, __ATOMIC_RELAXED);
    __atomic_store_n(&bkl_word, 0, __ATOMIC_RELEASE);
}

int bkl_mine(void)
{
    return __atomic_load_n(&bkl_owner, __ATOMIC_RELAXED) == cpu_index();
}

void tlb_release(uint64_t pml4)
{
    int me = cpu_index(), asked[MAXCPU];
    if (ncpu < 2)
        return;
    for (int i = 0; i < MAXCPU; i++) {
        asked[i] = i != me && cpus[i].online && cpus[i].cr3 == pml4;
        if (asked[i]) {
            __atomic_store_n(&cpus[i].flush, 1, __ATOMIC_SEQ_CST);
            gic_send_ipi(i, SGI_FLUSH);
        }
    }
    for (int i = 0; i < MAXCPU; i++)
        while (asked[i] && __atomic_load_n(&cpus[i].flush, __ATOMIC_ACQUIRE))
            cpu_relax();
}

/* ---- messages between CPUs ---- */

void smp_ipi(int sgi)
{
    if (sgi == SGI_FLUSH)
        leave(this_cpu);
    else if (sgi == SGI_STOP && stopping)
        stopped();
}

/* power off, restart, panic: every other CPU halted for good. One in user
   mode or idle takes the message; one waiting for the big lock looks at
   stopping itself; none holds it but the caller */
void smp_stop_others(void)
{
    if (ncpu <= 1 || stopping)
        return;
    stopping = 1;
    dsb_sy();
    int me = cpu_index(), left = 1;
    for (int i = 0; i < MAXCPU; i++)
        if (i != me && cpus[i].online)
            gic_send_ipi(i, SGI_STOP);
    for (uint64_t until = clock_ns() + 100000000ULL; left && clock_ns() < until; ) {
        left = 0;
        for (int i = 0; i < MAXCPU; i++)
            left += i != me && cpus[i].online;
        cpu_relax();
    }
    if (left)
        kprintf("rainyday: %d of %d other CPUs did not stop\n", left, ncpu - 1);
}

/* (as x86-64's: an idle CPU awake a while before it halts, ticket 0157) */
#define IDLE_POLL_NS 50000

int idle_poll(void)
{
    struct cpu *c = this_cpu;
    if (ncpu < 2)
        return 0;
    __atomic_store_n(&c->polling, 1, __ATOMIC_SEQ_CST);
    for (uint64_t until = clock_ns() + IDLE_POLL_NS; c->idle && clock_ns() < until; )
        cpu_relax();
    __atomic_store_n(&c->polling, 0, __ATOMIC_SEQ_CST);
    return !__atomic_load_n(&c->idle, __ATOMIC_SEQ_CST);
}

void smp_kick(void)
{
    if (ncpu < 2)
        return;
    int idle = -1;
    for (int i = 0; i < MAXCPU && idle < 0; i++)
        if (cpus[i].online && cpus[i].idle)
            idle = i;
    if (idle < 0)
        return;
    if (proc_any_runnable(1ULL << idle)) {
        __atomic_store_n(&cpus[idle].idle, 0, __ATOMIC_SEQ_CST);   /* (one message is enough) */
        if (!__atomic_load_n(&cpus[idle].polling, __ATOMIC_SEQ_CST))
            gic_send_ipi(idle, SGI_RESCHED);
    }
}

/* ---- starting the others ---- */

extern char secondary_start[];          /* boot.S */
uint64_t secondary_stack;

void secondary_main(void);
void secondary_main(void)
{
    struct cpu *c = this_cpu;
    cpu_init();
    vm_leave_idmap();
    gic_cpu_init();
    bkl_lock();
    c->ticks = ticks;
    c->since = clock_ns();
    timer_cpu_init();
    c->online = 1;
    ncpu++;
    scheduler();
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
        uint8_t *stack = kmalloc(KSTACK_SIZE);
        if (!stack)
            break;
        secondary_stack = ((uint64_t)stack + KSTACK_SIZE) & ~15UL;
        cpus[next].mpidr = id;
        dsb_sy();
        long r = psci(PSCI_CPU_ON, id, image_phys(secondary_start), (uint64_t)next);
        if (r != 0) {
            kprintf("rainyday: CPU %#llx did not start (PSCI: %ld)\n", (unsigned long long)id, r);
            kfree(stack);
            continue;
        }
        /* it takes the lock to count itself in: let it */
        uint64_t until = clock_ns() + 1000000000;
        bkl_unlock();
        while (!cpus[next].online && clock_ns() < until)
            cpu_relax();
        bkl_lock();
        if (!cpus[next].online) {
            kprintf("rainyday: CPU %#llx did not come up\n", (unsigned long long)id);
            break;                      /* (its stack and number stay its own) */
        }
        next++;
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

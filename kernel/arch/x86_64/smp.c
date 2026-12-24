/* Rainyday x86-64: starting the other CPUs, the big kernel lock, and keeping
   their TLBs right when page tables change. */
#include <stdint.h>
#include "asm/smp.h"
#include "apic.h"
#include "x86.h"
#include "tsc.h"
#include "asm/clock.h"
#include "asm/trap.h"
#include "asm/fpu.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../proc.h"
#include "../../spin.h"
#include "../../lib/string.h"
#include "../../multiboot.h"

struct cpu cpus[MAXCPU];
int ncpu = 1;

/* ---- the big kernel lock ---- */

static volatile int bkl_word;           /* 0 free, 1 taken */
static volatile int bkl_owner = -1;     /* the CPU holding it */

static int xchg(volatile int *p, int v)
{
    __asm__ volatile ("xchgl %0, (%1)" : "=r"(v) : "r"(p), "0"(v) : "memory");
    return v;
}

void kpti_user_flush(void);

/* a flush another CPU asked for: done here, as a waiter may hold the lock */
static void tlb_service(struct cpu *c)
{
    int f = c->flush;
    if (!f)
        return;
    if (f == 2 && c->cr3 == c->flush_pml4) {
        c->cr3 = vm_kernel_pml4();
        write_cr3(c->cr3);
    } else {
        /* (a release that finds other tables loaded since it was asked:
           a process's own, switched to meanwhile by a scheduler without
           the big lock (0192 step 3); leaving them would run it on the
           kernel's tables, and its next user access would fault for ever) */
        write_cr3(read_cr3());
    }
    kpti_user_flush();                  /* (PCID: the user's tables' entries too) */
    c->flush = 0;
}

static volatile int bkl_waiters;        /* CPUs spinning in bkl_lock (bkl_handover's cue) */

void bkl_lock(void)
{
    int me = cpu_index();
    if (xchg(&bkl_word, 1)) {
        __atomic_add_fetch(&bkl_waiters, 1, __ATOMIC_RELAXED);
        do {
            while (bkl_word) {
                tlb_service(&cpus[me]);
                __asm__ volatile ("pause" : : : "memory");
            }
        } while (xchg(&bkl_word, 1));
        __atomic_sub_fetch(&bkl_waiters, 1, __ATOMIC_RELAXED);
    }
    bkl_owner = me;
}

/* (yield, syscall_break) the lock to the CPUs that wait for it, if any:
   let go, keep away from it for a share of the time, and take it again.
   Only letting go is not enough: the CPU that did mostly wins it back at
   once, and a waiter let in gets one system call (ticket 0170). Nobody
   waiting: nothing. */
void bkl_handover(void)
{
    static uint64_t since[MAXCPU];      /* each CPU's last handover (or the first look) */
    int me = cpu_index();
    uint64_t now = clock_ns();
    if (!bkl_waiters) {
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
        tlb_service(&cpus[me]);
        __asm__ volatile ("pause" : : : "memory");
    }
    bkl_lock();
    since[me] = clock_ns();
}

void bkl_unlock(void)
{
    bkl_owner = -1;
    __asm__ volatile ("" : : : "memory");
    bkl_word = 0;                       /* (stores are not reordered on x86) */
}

int bkl_mine(void)
{
    return bkl_owner == cpu_index();
}

/* ---- TLBs ---- */

/* ask every other CPU that may hold translations of pml4, and wait */
static void shoot(uint64_t pml4, int how)
{
    int me = cpu_index(), all = pml4 == vm_kernel_pml4();
    int asked[MAXCPU];
    if (FINE_LOCKS)                     /* (the entries changed before each CPU's cr3 is read: vm_switch's pair) */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (int i = 0; i < MAXCPU; i++) {
        asked[i] = 0;
        if (i == me || !cpus[i].online || !(all || cpus[i].cr3 == pml4))
            continue;
        cpus[i].flush_pml4 = pml4;
        __asm__ volatile ("" : : : "memory");   /* (stores are not reordered on x86: the tables first) */
        cpus[i].flush = how;
        apic_send_ipi(cpus[i].apic_id, VEC_FLUSH);
        asked[i] = 1;
    }
    for (int i = 0; i < MAXCPU; i++)
        while (asked[i] && cpus[i].flush)
            __asm__ volatile ("pause" : : : "memory");
}

void tlb_shoot(uint64_t pml4)
{
    if (ncpu > 1)
        shoot(pml4, 1);
}

void tlb_release(uint64_t pml4)
{
    if (ncpu > 1)
        shoot(pml4, 2);
}

/* ---- messages between CPUs ---- */

void smp_ipi(int vector)
{
    if (vector == VEC_FLUSH)
        tlb_service(this_cpu);
    else if (vector == VEC_STOP)
        for (;;)
            __asm__ volatile ("cli; hlt");
    if (vector != VEC_SPURIOUS)
        apic_eoi();
}

/* power off, restart, panic: every other CPU halted for good. By NMI, as
   one waiting for the big lock has interrupts off; the lock is the only
   one a CPU holds, and the caller has it or panics, so none is left held. */
volatile int smp_stopping;
static volatile int nstopped;

void smp_stop_others(void)
{
    if (ncpu <= 1 || smp_stopping)
        return;
    smp_stopping = 1;
#ifdef __i386__                         /* (MFENCE came with SSE2) */
    __asm__ volatile ("lock addl $0, (%%esp)" ::: "memory", "cc");
#else
    __asm__ volatile ("mfence" ::: "memory");
#endif
    apic_send_nmi_others();
    for (uint64_t until = clock_ns() + 100000000ULL; nstopped < ncpu - 1 && clock_ns() < until; )
        __asm__ volatile ("pause");
    if (nstopped < ncpu - 1)
        kprintf("rainyday: %d of %d other CPUs did not stop\n", ncpu - 1 - nstopped, ncpu - 1);
}

void smp_stopped_here(void)
{
    __atomic_add_fetch(&nstopped, 1, __ATOMIC_SEQ_CST);
    for (;;)
        __asm__ volatile ("cli; hlt");
}

/* An idle CPU stays awake this long before it halts, watching its idle
   flag (ticket 0157). Work is often handed straight back (an NT call and
   NOT's answer, a pipe's two ends): a halted virtual CPU takes the
   hypervisor's wakeup, tens of microseconds, each time; one awake sees
   the flag cleared at once. As Linux's guest haltpoll. Interrupts stay
   masked meanwhile (a device's waits at most this long). */
#define IDLE_POLL_NS 50000

int idle_poll(void)
{
    struct cpu *c = this_cpu;
    if (ncpu < 2)
        return 0;
    __atomic_store_n(&c->polling, 1, __ATOMIC_SEQ_CST);
    for (uint64_t until = clock_ns() + IDLE_POLL_NS; c->idle && clock_ns() < until; )
        __asm__ volatile ("pause" ::: "memory");
    /* polling off before the last look: a kick after it sends the IPI,
       one before it cleared idle (smp_kick: the other order) */
    __atomic_store_n(&c->polling, 0, __ATOMIC_SEQ_CST);
    return !__atomic_load_n(&c->idle, __ATOMIC_SEQ_CST);
}

/* something is runnable and a CPU is idle: wake it (halted: by IPI) */
void smp_kick(void)
{
    if (ncpu < 2)
        return;
    /* the first idle CPU that may run something queued (a thread's
       affinity may leave out the first idle one) */
    for (int i = 0; i < MAXCPU; i++)
        if (cpus[i].online && cpus[i].idle && proc_any_runnable(1ULL << i)) {
            __atomic_store_n(&cpus[i].idle, 0, __ATOMIC_SEQ_CST);  /* (one message is enough) */
            if (!__atomic_load_n(&cpus[i].polling, __ATOMIC_SEQ_CST))
                apic_send_ipi(cpus[i].apic_id, VEC_RESCHED);      /* (awake: it sees idle cleared) */
            return;
        }
}

/* ---- starting the others ---- */

#define TRAMP 0x7000                    /* a page below 1 MiB the kernel does not use */

extern char ap_tramp_start[], ap_tramp_end[];
extern uint32_t ap_tramp_cr3, ap_tramp_cr0, ap_tramp_cr4, ap_tramp_efer;
extern uint64_t ap_tramp_stack, ap_tramp_entry;

static volatile int ap_booting;
static uint64_t bsp_cr4;

/* where a trampoline variable is in the copy at TRAMP */
static void *tramp_var(void *sym)
{
    return (char *)P2V(TRAMP) + ((char *)sym - ap_tramp_start);
}

void ap_main(void)
{
    int i = ap_booting;
    cpu_init_ap(i);                     /* GDT and its TSS, IDT, the syscall MSRs */
    write_cr4(bsp_cr4);
    if (fpu_xfeatures)
        xsetbv(0, fpu_xfeatures);
    cpus[i].cr3 = vm_kernel_pml4();
    cpus[i].ticks = ticks;
    cpus[i].since = clock_ns();
    write_cr3(cpus[i].cr3);
    apic_ap_init();
    bkl_lock();
    cpus[i].online = 1;
    ncpu++;
    scheduler();
}

/* the trampoline at TRAMP, its page tables (the kernel's, and the first
   GiB where it runs while paging goes on) made once; entry where it goes
   (each CPU's stack: tramp_stack) */
static uint64_t tramp_pml4;

int tramp_setup(void (*entry)(void))
{
    if (!tramp_pml4) {
        if (!boot_ram(TRAMP, PAGE_SIZE)) {
            kprintf("rainyday: page %#x is not free RAM: no trampoline (the other CPUs stay off, no S3)\n", TRAMP);
            return -1;
        }
        tramp_pml4 = vm_tramp_tables();
        if (!tramp_pml4)
            return -1;
    }
    memcpy(P2V(TRAMP), ap_tramp_start, (size_t)(ap_tramp_end - ap_tramp_start));
    bsp_cr4 = read_cr4();
    *(uint32_t *)tramp_var(&ap_tramp_cr3) = (uint32_t)tramp_pml4;
    *(uint32_t *)tramp_var(&ap_tramp_cr0) = (uint32_t)read_cr0();
    *(uint32_t *)tramp_var(&ap_tramp_cr4) = (uint32_t)(bsp_cr4 & 0x6A0);   /* PAE, PGE, OSFXSR, OSXMMEXCPT */
    *(uint32_t *)tramp_var(&ap_tramp_efer) = (uint32_t)(rdmsr(MSR_EFER) & ~0x400UL);   /* (not LMA) */
    *(uint64_t *)tramp_var(&ap_tramp_entry) = (uintptr_t)entry;
    return 0;
}

void tramp_stack(uint64_t top)
{
    *(uint64_t *)tramp_var(&ap_tramp_stack) = top;
}

void smp_start(void)
{
    cpus[0].apic_id = apic_id();
    cpus[0].online = 1;
    cpus[0].cr3 = read_cr3();
    if (!apic_active() || acpi.ncpu < 2)
        return;
    if (tramp_setup(ap_main) < 0)
        return;
    int next = 1;
    for (int k = 0; k < acpi.ncpu && next < MAXCPU; k++) {
        uint32_t id = acpi.apic_id[k];
        if (id == cpus[0].apic_id)
            continue;
        uint8_t *stack = kmalloc(KSTACK_SIZE);
        if (!stack)
            break;
        tramp_stack((uintptr_t)(stack + KSTACK_SIZE));
        ap_booting = next;
        cpus[next].apic_id = id;
        apic_start_cpu(id, TRAMP);
        /* it takes the lock to count itself in: let it */
        uint64_t until = clock_ns() + 1000000000;
        bkl_unlock();
        while (!cpus[next].online && clock_ns() < until)
            __asm__ volatile ("pause" : : : "memory");
        bkl_lock();
        if (!cpus[next].online) {
            kprintf("rainyday: CPU with APIC id %u did not start\n", id);
            continue;                   /* (its stack stays: it may yet run on it) */
        }
        next++;
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

/* Rainyday mips: several CPUs, as MIPS's own multiprocessors have them (the
   "coherent processing system"): the coherence manager's registers (CM: where
   the others are, and their first address), the power controller (CPC: it starts
   them) and the global interrupt controller (GIC: the board's interrupts,
   and messages between CPUs). From the MIPS documents of the three.
   A CPU without a CM (24K) is alone. The rest is arch/common/smp.c.

   What is started: the other processors of this core, as QEMU's Malta has
   its CPUs. Another core must first set up its caches and join the
   coherent domain: not written, there is no board to try it on (0167). */
#include <stdint.h>
#include "asm/clock.h"
#include "asm/cpu.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kprintf.h"
#include "../common/common.h"
#include "mips.h"

struct cpu_entry cpu_entries[MAXCPU] __attribute__((aligned(64)));
_Static_assert(sizeof(struct cpu_entry) == 1 << CE_SHIFT && __builtin_offsetof(struct cpu_entry, pgd) == CE_PGD, "entry.S");

#define CPC_PA 0x1BDE0000u              /* (where Malta's memory map leaves room for them) */
#define GIC_PA 0x1BDC0000u

/* the CM: its global block, this CPU's (CL), and the one CL_OTHER names (CO) */
#define GCR_CONFIG    0x0000            /* 7:0 the cores, less one */
#define GCR_BASE      0x0008
#define GCR_GIC_BASE  0x0080            /* bit 0: on */
#define GCR_CPC_BASE  0x0088
#define GCR_GIC_THERE 0x00D0
#define GCR_CPC_THERE 0x00F0
#define GCR_CL_CONFIG 0x2010            /* 9:0 this core's processors, less one */
#define GCR_CL_OTHER  0x2018
#define GCR_CO_RESET  0x4020            /* where that one starts */
#define CPC_CL_VP_STOP 0x2020
#define CPC_CL_VP_RUN 0x2028
#define CPC_CL_VP_RUNNING 0x2030

#define GIC_CONFIG    0x0000            /* 23:16 the interrupts / 8, less one */
#define GIC_POL       0x0100            /* a bit each: active high */
#define GIC_TRIG      0x0180            /* edges */
#define GIC_WEDGE     0x0280            /* one raised (bit 31) or put down by writing its number */
#define GIC_RMASK     0x0300
#define GIC_SMASK     0x0380
#define GIC_PIN(n)    (0x0500 + 4 * (n))        /* bit 31, and the CPU's line less 2 */
#define GIC_VP(n)     (0x2000 + 32 * (n))       /* the processors it goes to */
#define GIC_VL_CTL    0x8000            /* this processor's own: bit 1: its timer comes through here */
#define GIC_VL_RMASK  0x800C            /* what of its own may interrupt: off; on */
#define GIC_VL_SMASK  0x8010
#define GIC_VL_TIMER  0x8048
#define GIC_I8259     3                 /* Malta: the i8259s' output */

/* (registers in the CPU's byte order) */
static uint32_t cm, gic, nsrc;          /* KSEG1 addresses, 0: none; the GIC's interrupts */
static uint32_t rd(uint32_t a) { return *(volatile uint32_t *)(unsigned long)a; }
static void wr(uint32_t a, uint32_t v) { *(volatile uint32_t *)(unsigned long)a = v; }
static inline void sync(void) { __asm__ volatile ("sync" : : : "memory"); }

static uint32_t message(int cpu) { return nsrc - 1 - (uint32_t)cpu; }

static void route(uint32_t src, uint32_t line, uint32_t vp, int edge)
{
    uint32_t reg = src / 32 * 4, bit = 1u << (src & 31);
    wr(gic + GIC_RMASK + reg, bit);
    wr(gic + GIC_POL + reg, rd(gic + GIC_POL + reg) | bit);
    wr(gic + GIC_TRIG + reg, edge ? rd(gic + GIC_TRIG + reg) | bit : rd(gic + GIC_TRIG + reg) & ~bit);
    wr(gic + GIC_PIN(src), 1u << 31 | (line - 2));
    wr(gic + GIC_VP(src), 1u << vp);
    wr(gic + GIC_SMASK + reg, bit);
}

/* before the interrupts: is there a CM, and a GIC the board's go through */
void cps_init(void)
{
    if (!(read_c0(16, 1) >> 31) || !(read_c0(16, 2) >> 31) || !(read_c0(16, 3) >> 29 & 1))
        return;
    uint32_t pa = read_c0(15, 3) << 4;  /* CMGCRBase */
    if (pa >= DIRECT_MAP_SIZE || (rd(KSEG1 + pa + GCR_BASE) & ~0x7FFFu) != pa)
        return;                         /* (QEMU with one CPU: the bit, and no CM) */
    cm = KSEG1 + pa;
    if (!(rd(cm + GCR_GIC_THERE) & 1))
        return;
    wr(cm + GCR_GIC_BASE, GIC_PA | 1);
    sync();
    gic = KSEG1 + GIC_PA;
    nsrc = ((rd(gic + GIC_CONFIG) >> 16 & 0xFF) + 1) * 8;
    cpus[0].id = read_c0(15, 1) & 0x3FF;
    route(GIC_I8259, 2, (uint32_t)cpus[0].id, 0);
}

void gic_cpu_setup(void)                /* this CPU's own lines */
{
    if (!gic)
        return;
    wr(gic + GIC_VL_RMASK, 0x7F);       /* (after a reset the GIC's own timer is let through: it rang once its count was round, for ever) */
    if (rd(gic + GIC_VL_CTL) & 2) {
        wr(gic + GIC_VL_TIMER, 1u << 31 | 5);   /* (line 7, where a CPU without a GIC has it) */
        wr(gic + GIC_VL_SMASK, 1u << 2);
    }
}

/* ---- messages ---- */

void ipi_send(int cpu, int what)
{
    (void)what;                         /* (the receiver looks at what is asked of it) */
    sync();
    wr(gic + GIC_WEDGE, 1u << 31 | message(cpu));
}

void ipi_handle(void)
{
    wr(gic + GIC_WEDGE, message(cpu_index()));
    sync();
    smp_ipi(IPI_FLUSH);
    smp_ipi(IPI_STOP);
}

/* ---- the CPUs' counters: Count is each CPU's own, and clock_ns() one clock ---- */

static volatile uint32_t asked, answered;
static volatile uint64_t answer;

/* the new CPU asks the first for its counter again and again; the quickest
   answer is the best one: its Count lay between the two readings here */
static void counter_match(void)
{
    uint32_t best = ~0u, off = 0;
    uint64_t theirs = 0;
    for (uint32_t i = 1; i <= 100; i++) {
        uint32_t t0 = read_c0(9, 0);
        asked = i;
        sync();
        while (answered != i)
            cpu_relax();
        sync();
        theirs = answer;
        uint32_t took = read_c0(9, 0) - t0;
        if (took < best) {
            best = took;
            off = (uint32_t)theirs - (t0 + took / 2);
        }
    }
    if (off + best > 2 * best)          /* (not within what was measured: moved) */
        write_c0(read_c0(9, 0) + off, 9, 0);
    cycles_from(theirs);
    asked = ~0u;
    sync();
}

static int counter_tell(void)           /* the first CPU's side; -1: nobody asks (for a second) */
{
    uint32_t done = 0;
    for (uint64_t until = clock_ns() + 1000000000; clock_ns() < until; ) {
        uint32_t i = asked;
        if (i == ~0u)
            return 0;
        if (i == done)
            continue;
        sync();
        answer = cycles();
        sync();
        answered = done = i;
        sync();
        until = clock_ns() + 1000000000;
    }
    return -1;
}

/* ---- starting them ---- */

extern char secondary_start[];          /* boot.S, page-aligned */
uint64_t secondary_stack;
uint32_t secondary_index, secondary_config;

void secondary_setup(void)
{
    cpu_init();
    vm_switch(vm_kernel_pml4());
    counter_match();
}

void secondary_main(void);
void secondary_main(void)
{
    smp_unparked();
    secondary_setup();
    write_c0(read_c0(12, 0) | ST_IM_PIC | ST_IM_IPI, 12, 0);     /* (as the first's: a thread's mask goes with it) */
    smp_joined();
}

/* the CPU next, whose stack is in secondary_stack; -1: it did not ask */
static int start(int next)
{
    uint32_t vp = (uint32_t)cpus[next].id;
    secondary_index = (uint32_t)next;
    asked = answered = 0;
    wr(cm + GCR_CL_OTHER, vp);
    sync();
    wr(cm + GCR_CO_RESET, (uint32_t)(unsigned long)secondary_start - KSEG0 + KSEG1);
    sync();
    wr(KSEG1 + CPC_PA + CPC_CL_VP_RUN, 1u << vp);
    return counter_tell();
}

/* hibernation (arch/common/hibernate.c) */
long hib_cpu_on(int cpu) { return start(cpu); }
void hib_cpu_off(void)
{
    sync();
    wr(KSEG1 + CPC_PA + CPC_CL_VP_STOP, 1u << cpus[cpu_index()].id);
}
int hib_cpu_is_off(int cpu) { return !(rd(KSEG1 + CPC_PA + CPC_CL_VP_RUNNING) >> cpus[cpu].id & 1); }

void smp_start(void)
{
    if (!gic || !(rd(cm + GCR_CPC_THERE) & 1))
        return;
    wr(cm + GCR_CPC_BASE, CPC_PA | 1);
    sync();
    if (rd(cm + GCR_CONFIG) & 0xFF)
        kprintf("rainyday: %u more cores: left alone\n", (unsigned)(rd(cm + GCR_CONFIG) & 0xFF));
    int n = (int)(rd(cm + GCR_CL_CONFIG) & 0x3FF) + 1;
    route(message(0), 3, (uint32_t)cpus[0].id, 1);
    write_c0(read_c0(12, 0) | ST_IM_IPI, 12, 0);
    secondary_config = read_c0(16, 0);
    for (int next = 1; next < n && next < MAXCPU; next++) {
        uint32_t vp = (uint32_t)cpus[0].id + (uint32_t)next;
        secondary_stack = smp_stack();
        if (!secondary_stack)
            break;
        cpus[next].id = vp;
        route(message(next), 3, vp, 1);
        if (start(next) < 0 || smp_wait_for(next) < 0) {
            kprintf("rainyday: CPU %u did not come up\n", (unsigned)vp);
            break;                      /* (its stack and number stay its own) */
        }
    }
    kprintf("rainyday: %d CPU%s online\n", ncpu, ncpu == 1 ? "" : "s");
}

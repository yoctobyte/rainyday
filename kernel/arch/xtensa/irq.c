/* Rainyday Xtensa (ESP32-S3): what vectors.S hands to C. A level-1 interrupt
 * or an exception (a system call, a fault) arrives as one trap(tf); PS.UM
 * in the frame says whether a program was running.
 *
 * Interrupts: the CPU has 32, at fixed levels; the kernel uses level-1
 * ones. A peripheral's interrupt (a "source", 99 of them) reaches a CPU
 * interrupt through the interrupt matrix: one register per source holds
 * the CPU interrupt number. The tick is CPU interrupt 6 (CCOMPARE0).
 */
#include <stdint.h>
#include "asm/io.h"
#include "asm/irq.h"
#include "asm/smp.h"
#include "asm/trap.h"
#include "asm/trapframe.h"
#include "../../proc.h"
#include "../../kprintf.h"
#include "../../panic.h"
#include "../../console.h"
#include "../../random.h"

void tick_interrupt(void);              /* clock.c */
extern char probe_store[], probe_load[], probe_fail[];     /* entry.S */
int tick_line(void);

#define MATRIX          0x600C2000u     /* INTERRUPT_CORE0: a map register per source */
#define NSOURCE         99
#define UART0_SOURCE    27

/* the level-1, level-triggered CPU interrupts free for sources (0 and 4
   are the Wi-Fi blobs' by ESP-IDF's convention) */
static const uint8_t free_ints[] = { 1, 2, 3, 5, 8, 9, 12, 13, 17, 18 };
#define NINT 32

static struct {
    int source;                         /* -1: none */
    void (*fn)(void);
    void (*fn_arg)(void *);
    void *arg;
} ints[NINT];

static uint32_t intenable;

static void int_unmask(int n)
{
    intenable |= 1u << n;
    __asm__ volatile ("wsr.intenable %0\n\trsync" : : "a"(intenable));
}

static int route(int source, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    if (source < 0 || source >= NSOURCE)
        return -1;
    for (unsigned i = 0; i < sizeof free_ints; i++) {
        int n = free_ints[i];
        if (ints[n].fn || ints[n].fn_arg)
            continue;
        ints[n].source = source;
        ints[n].fn = fn;
        ints[n].fn_arg = fn_arg;
        ints[n].arg = arg;
        writel((uint32_t)n, REG(MATRIX + 4u * (uint32_t)source));
        int_unmask(n);
        return n;
    }
    return -1;
}

void irq_register(int irq, void (*fn)(void))
{
    if (route(irq, fn, 0, 0) < 0)
        kprintf("rainyday: no CPU interrupt left for source %d\n", irq);
}

int irq_register_arg(int irq, void (*fn)(void *), void *arg)
{
    return route(irq, 0, fn, arg) < 0 ? -1 : 0;
}

void irq_unregister_arg(int irq, void (*fn)(void *), void *arg)
{
    for (int n = 0; n < NINT; n++)
        if (ints[n].source == irq && ints[n].fn_arg == fn && ints[n].arg == arg) {
            intenable &= ~(1u << n);
            __asm__ volatile ("wsr.intenable %0\n\trsync" : : "a"(intenable));
            ints[n].fn_arg = 0;
            ints[n].source = -1;
        }
}

/* ---- for code that picks its own CPU interrupt (the Wi-Fi library's
   OS table, wifi_osi.c: it takes 0 and 4, kept out of free_ints) ---- */
int xtensa_irq_depth;                   /* > 0: in an interrupt handler */

int xtensa_int_bind(int n, void (*fn)(void *), void *arg)
{
    if (n < 0 || n >= NINT || n == tick_line() || ints[n].fn)
        return -1;
    ints[n].fn_arg = fn;
    ints[n].arg = arg;
    return 0;
}

void xtensa_int_route(int source, int n)       /* source to CPU interrupt n (not unmasked here) */
{
    if (source >= 0 && source < NSOURCE && n >= 0 && n < NINT) {
        ints[n].source = source;
        writel((uint32_t)n, REG(MATRIX + 4u * (uint32_t)source));
    }
}

void xtensa_ints_on(uint32_t mask)
{
    mask &= ~(1u << tick_line());
    intenable |= mask;
    __asm__ volatile ("wsr.intenable %0\n\trsync" : : "a"(intenable));
}

void xtensa_ints_off(uint32_t mask)
{
    mask &= ~(1u << tick_line());
    intenable &= ~mask;
    __asm__ volatile ("wsr.intenable %0\n\trsync" : : "a"(intenable));
}

void irq_unmask(int irq)
{
    for (int n = 0; n < NINT; n++)
        if (ints[n].source == irq)
            int_unmask(n);
}

/* PCI's: no PCI here */
int msi_alloc(void (*fn)(void)) { (void)fn; return -1; }
int msi_alloc_arg(void (*fn)(void *), void *arg) { (void)fn; (void)arg; return -1; }
void msi_free(int vec) { (void)vec; }
int irq_register_gsi(uint32_t gsi, void (*fn)(void), int pci) { (void)gsi; (void)fn; (void)pci; return -1; }
int irq_register_pci(uint32_t gsi, void (*fn)(void), void (*fn_arg)(void *), void *arg)
{
    (void)gsi; (void)fn; (void)fn_arg; (void)arg;
    return -1;
}
void irq_unregister_pci(uint32_t gsi, void (*fn_arg)(void *), void *arg) { (void)gsi; (void)fn_arg; (void)arg; }

void irq_init(void)
{
    for (int n = 0; n < NINT; n++)
        ints[n].source = -1;
    for (int s = 0; s < NSOURCE; s++)   /* nothing routed but what is asked for */
        writel(16, REG(MATRIX + 4u * (uint32_t)s));     /* (16: a level-5 interrupt kept off) */
    irq_register(UART0_SOURCE, console_irq);
    console_irq_enable();
    int_unmask(tick_line());
}

/* ---- counts: /proc/interrupts and /proc/stat's intr ---- */

static uint32_t counts[MAXCPU][NINT];

uint64_t irq_total(void)
{
    uint64_t t = 0;
    for (int c = 0; c < MAXCPU; c++)
        for (int i = 0; i < NINT; i++)
            t += counts[c][i];
    return t;
}

#define APPEND(...) do { \
        if (len < (long)n) \
            len += ksnprintf(buf + len, n - (size_t)len, __VA_ARGS__); \
    } while (0)

/* Linux's layout: a column per CPU, then the CPU interrupt's source */
long arch_interrupts(char *buf, size_t n)
{
    long len = 0;
    APPEND("    ");
    for (int c = 0; c < MAXCPU; c++)
        if (cpus[c].online)
            APPEND("       CPU%-2d", c);
    APPEND("\n");
    for (int i = 0; i < NINT; i++) {
        if (i != tick_line() && ints[i].source < 0)
            continue;
        APPEND("%3d:", i);
        for (int c = 0; c < MAXCPU; c++)
            if (cpus[c].online)
                APPEND(" %10u", counts[c][i]);
        if (i == tick_line())
            APPEND("  Xtensa   CCOMPARE0      timer\n");
        else
            APPEND("  matrix   source %-7d %s\n", ints[i].source,
                   ints[i].source == UART0_SOURCE ? "serial" : "");
    }
    return len;
}

/* ---- the big kernel lock: one CPU so far, so a holder and a count of
   nothing; the same calls as the PC's ---- */

struct cpu cpus[MAXCPU];
int ncpu = 1;
static volatile int bkl_held;

void bkl_lock(void)
{
    while (bkl_held)
        panic("the big kernel lock taken twice on one CPU");
    bkl_held = 1;
}

void bkl_unlock(void)
{
    bkl_held = 0;
}

int bkl_mine(void)
{
    return bkl_held;
}

void bkl_handover(void)
{
}

/* ---- trap ---- */

static const char *const causes[] = {
    "illegal instruction", "syscall", "instruction fetch error", "load/store error",
    "level-1 interrupt", "alloca", "integer divide by zero", "reserved 7",
    "privileged", "load/store alignment", "reserved 10", "reserved 11",
    "instruction PIF data error", "load/store PIF data error",
    "instruction PIF address error", "load/store PIF address error",
};

static void dump(const struct trapframe *tf)
{
    kprintf("rainyday: exception %u (%s) at pc %#x, address %#x, ps %#x\n", tf->exccause,
            tf->exccause < sizeof causes / sizeof causes[0] ? causes[tf->exccause] : "?",
            tf->pc, tf->excvaddr, tf->ps);
    for (int i = 0; i < 16; i += 4)
        kprintf("  a%-2d %08x  a%-2d %08x  a%-2d %08x  a%-2d %08x\n", i, tf->a[i], i + 1,
                tf->a[i + 1], i + 2, tf->a[i + 2], i + 3, tf->a[i + 3]);
}

static void interrupts(int user)
{
    uint32_t pending;
    __asm__ volatile ("rsr.interrupt %0" : "=a"(pending));
    pending &= intenable;
    for (int n = 0; pending; n++, pending >>= 1) {
        if (!(pending & 1))
            continue;
        counts[cpu_index()][n]++;
        random_add_interrupt(n);
        xtensa_irq_depth++;
        if (n == tick_line()) {
            tick_interrupt();
            timer_tick(user);
        } else if (ints[n].fn) {
            ints[n].fn();
        } else if (ints[n].fn_arg) {
            ints[n].fn_arg(ints[n].arg);
        }
        xtensa_irq_depth--;
    }
}

/* the instruction at pc, 3 bytes, read as whole words (the instruction
   bus allows nothing else) */
static uint32_t insn_at(uint32_t pc)
{
    const volatile uint32_t *w = (const volatile uint32_t *)(unsigned long)(pc & ~3u);
    uint64_t two = w[0] | (uint64_t)w[1] << 32;
    return (uint32_t)(two >> (8 * (pc & 3))) & 0xffffff;
}

/* MOVSP at, as (a frame changing size: alloca, a variable-length array,
   pxx's prologue for a large frame) traps when the caller's frame is not
   in the register file: its a0..a3 are then in the 16 bytes below the
   old stack pointer, where an underflow would no longer look once the
   pointer moves. Move them below the new one and do the MOVSP (as Linux's
   fast_alloca and ESP-IDF's _xt_alloca_exc do). user_entry has spilled
   every frame but this one, so there is no other case. 0: not a MOVSP,
   or its stack is not the program's. */
static int movsp(struct trapframe *tf)
{
    uint32_t i = insn_at(tf->pc);
    if ((i & 0xfff00f) != 0x001000)
        return 0;
    uint32_t to = (i >> 4) & 15, from = (i >> 8) & 15;
    uint32_t old = tf->a[1], new = tf->a[from];
    if (!uvm_range_ok(current, old - 16, 16) || !uvm_range_ok(current, new - 16, 16))
        return 0;
    uint32_t save[4];
    for (int k = 0; k < 4; k++)
        save[k] = ((uint32_t *)(unsigned long)(old - 16))[k];
    for (int k = 0; k < 4; k++)
        ((uint32_t *)(unsigned long)(new - 16))[k] = save[k];
    tf->a[to] = new;
    tf->pc += 3;
    return 1;
}

void trap(struct trapframe *tf)
{
    int user = (tf->ps & PS_UM) != 0;
    if (tf->exccause == EXCCAUSE_SYSCALL && user) {
        tf->pc += SYSCALL_INSN_SIZE;    /* (a restart steps back) */
        tf->vector = SYSCALL_VECTOR;
        tf_set_ret(tf, (uint64_t)syscall_dispatch(tf));    /* (it takes the lock) */
        user_return(tf);                /* (and this lets it go) */
        return;
    }
    if (tf->exccause == EXCCAUSE_ALLOCA && user && movsp(tf))
        return;
    if (user && current)
        acct_enter(current);
    int took = !bkl_mine();
    if (took) {
        bkl_lock();
        ticks_catch_up();
    }
    if (user && current)
        current->orig_nr = (uint64_t)-1;        /* not a syscall */
    if (tf->exccause == EXCCAUSE_LEVEL1) {
        interrupts(user);
    } else if (user && current) {
        dump(tf);
        proc_kill_self(SIGSEGV);
    } else if (tf->pc == (uint32_t)(unsigned long)probe_store ||
               tf->pc == (uint32_t)(unsigned long)probe_load) {
        tf->pc = (uint32_t)(unsigned long)probe_fail;      /* (entry.S: a probe that faulted) */
    } else {
        dump(tf);
        panic("unhandled exception in the kernel");
    }
    if (user) {
        user_return(tf);
    } else if (took) {
        bkl_unlock();
    }
}

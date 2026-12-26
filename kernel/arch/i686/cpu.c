/* Rainyday i686: each CPU's GDT, IDT and task segments, its protections, and
   the exception handler. As x86-64's, for 32 bits. */
#include <stdint.h>
#include "asm/layout.h"
#include "asm/trap.h"
#include "asm/smp.h"
#include "asm/clock.h"
#include "asm/vdso.h"
#include "../x86_64/x86.h"
#include "../x86_64/irq.h"
#include "../x86_64/apic.h"
#include "../x86_64/efi.h"
#include "../../mm.h"
#include "../../mm/vm.h"
#include "../../kprintf.h"
#include "../../kprof.h"
#include "../../panic.h"
#include "../../proc.h"
#include "../../vdso.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "../../errno.h"

struct efi_info efi_info;               /* (multiboot.c, setup.c: no UEFI stub here) */

struct tss {
    uint32_t link, esp0, ss0, esp1, ss1, esp2, ss2, cr3, eip, eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, es, cs, ss, ds, fs, gs, ldt;
    uint16_t trap, iomap_base;
};
_Static_assert(sizeof(struct tss) == 104, "tss");

struct idt_gate { uint16_t offset_low, selector, type, offset_high; };
struct table_ptr { uint16_t limit; uint32_t base; } __attribute__((packed));

#define GDT_ENTRIES (TSS_SEL / 8 + 2 * MAXCPU)
#define DF_STACK 4096
static struct cpu_tables {
    uint64_t gdt[GDT_ENTRIES];          /* its own: the TLS segments are the running thread's */
    struct idt_gate idt[SYSCALL_INT + 1];
    struct tss tss, df;                 /* df: the task a double fault switches to */
    uint8_t df_stack[DF_STACK] __attribute__((aligned(16)));
} __attribute__((aligned(4096))) cpu_tables[MAXCPU];    /* (KPTI: mapped for a program, so nothing else is in its pages) */

/* KPTI: where a trap from user mode arrives, before the kernel's tables are
   there: esp0 points at kstack, the current process's stack (entry.S).
   (4 KiB: an NMI on the way in or out runs its handler here) */
static struct entry_area {
    uint8_t stack[4096 - 16];
    uint32_t kstack, pad[3];
} __attribute__((aligned(4096))) entry_area[MAXCPU];
_Static_assert(sizeof(struct entry_area) == 4096, "entry_area");

static int pti_want;                    /* pti=on (off by default as on x86-64: 0163) */
static uint8_t kpti_on;

uint32_t kpti_stack(void);              /* (entry.S's) */
uint32_t kpti_stack(void)
{
    return kpti_on ? (uint32_t)(uintptr_t)&entry_area[cpu_index()].kstack : 0;
}

/* at the first process (vm.c): its tables with the user's half ready, by
   map(address, length, writable) */
int kpti_start(void (*map)(uint32_t va, uint32_t len, int write))
{
    extern char entry_text_start[], entry_text_end[];
    if (kpti_on || !pti_want)
        return kpti_on;
    map((uint32_t)(uintptr_t)entry_text_start, (uint32_t)(entry_text_end - entry_text_start), 0);
    map((uint32_t)(uintptr_t)cpu_tables, sizeof cpu_tables, 1);
    map((uint32_t)(uintptr_t)entry_area, sizeof entry_area, 1);
    kpti_on = 1;
    kprintf("rainyday: KPTI on (pti=on): user mode runs on tables with only the entry pages of the kernel\n");
    return 1;
}

extern uint32_t isr_table[VEC_MSI0 + NMSI];
extern char syscall_int[], double_fault_task[], seg_pops[], seg_pop_gs[], seg_pops_end[];

static uint64_t tss_desc(const struct tss *t)
{
    uint32_t base = (uint32_t)(uintptr_t)t;
    return (sizeof *t - 1) | (uint64_t)(base & 0xFFFFFF) << 16 | 0x89ULL << 40 | (uint64_t)(base >> 24) << 56;
}

static void set_gate(struct idt_gate *g, uint32_t handler, uint16_t type)
{
    *g = (struct idt_gate){ (uint16_t)handler, KERNEL_CS, type, (uint16_t)(handler >> 16) };
}

static void load_tables(int cpu)
{
    struct cpu_tables *c = &cpu_tables[cpu];
    uint16_t tsel = (uint16_t)(TSS_SEL + 16 * cpu), dfsel = (uint16_t)(DF_TSS_SEL + 16 * cpu);
    memset(c, 0, sizeof *c);
    c->gdt[KERNEL_CS / 8] = 0x00CF9A000000FFFF;
    c->gdt[KERNEL_DS / 8] = 0x00CF92000000FFFF;
    c->gdt[USER_CS / 8]   = 0x00CFFA000000FFFF;
    c->gdt[USER_DS / 8]   = 0x00CFF2000000FFFF;
    c->gdt[tsel / 8]  = tss_desc(&c->tss);
    c->gdt[dfsel / 8] = tss_desc(&c->df);
    c->tss.ss0 = KERNEL_DS;
    c->tss.iomap_base = c->df.iomap_base = sizeof(struct tss);  /* no I/O permission bitmap */
    c->df.cr3 = (uint32_t)vm_kernel_pml4();
    c->df.eip = (uint32_t)(uintptr_t)double_fault_task;
    c->df.eflags = 2;
    c->df.esp = (uint32_t)(uintptr_t)(c->df_stack + DF_STACK);
    c->df.cs = KERNEL_CS;
    c->df.ss = c->df.ds = c->df.es = KERNEL_DS;

    for (int i = 0; i < VEC_MSI0 + NMSI; i++)
        set_gate(&c->idt[i], isr_table[i], 0x8E00);     /* present, DPL 0, 32-bit interrupt gate */
    c->idt[3].type = c->idt[4].type = 0xEE00;           /* int3 and into: user mode may raise them */
    c->idt[8] = (struct idt_gate){ 0, dfsel, 0x8500, 0 };   /* a task gate */
    set_gate(&c->idt[SYSCALL_INT], (uint32_t)(uintptr_t)syscall_int, 0xEE00);

    struct table_ptr g = { sizeof c->gdt - 1, (uint32_t)(uintptr_t)c->gdt };
    struct table_ptr i = { sizeof c->idt - 1, (uint32_t)(uintptr_t)c->idt };
    __asm__ volatile (
        "lgdt %[g]\n\t"
        "lidt %[i]\n\t"
        "ljmp %[cs], $1f\n"
        "1:\n\t"
        "movw %w[ds], %%ds\n\t"
        "movw %w[ds], %%es\n\t"
        "movw %w[ds], %%ss\n\t"
        "movw %w[none], %%fs\n\t"
        "movw %w[none], %%gs\n\t"
        "ltr %w[tss]"
        : : [g] "m"(g), [i] "m"(i), [cs] "i"(KERNEL_CS), [ds] "r"(KERNEL_DS), [none] "r"(0), [tss] "r"(tsel)
        : "memory");
    /* (after a sleep: where the running process's traps arrive, as before) */
    c->tss.esp0 = kpti_on ? kpti_stack() : entry_area[cpu].kstack;
}

void cpu_load_tls(const uint64_t *d)
{
    uint64_t *g = cpu_tables[cpu_index()].gdt;
    for (int i = 0; i < 3; i++)
        g[GDT_TLS + i] = d[i];
}

/* the stack a trap from user mode arrives on: the current process's */
void cpu_set_kernel_stack(uint64_t top)
{
    entry_area[cpu_index()].kstack = (uint32_t)top;
    cpu_tables[cpu_index()].tss.esp0 = kpti_on ? kpti_stack() : (uint32_t)top;
}

/* ---- features and protections (as arch/x86_64/cpu.c explains them) ---- */

#define CR4_SMEP (1u << 20)
#define CR4_SMAP (1u << 21)
extern uint8_t uaccess_smap;
static int no_smep, no_smap;

int cpu_protect_param(const char *w)
{
    if (strcmp(w, "nosmep") == 0)
        no_smep = 1;
    else if (strcmp(w, "nosmap") == 0)
        no_smap = 1;
    else if (strcmp(w, "pti=on") == 0)
        pti_want = 1;
    else if (strcmp(w, "pti=off") == 0 || strcmp(w, "nopti") == 0)
        pti_want = 0;
    else
        return 0;
    return 1;
}

void cpu_protect(void)
{
    uint32_t r[4], cr4 = read_cr4();
    cpuid(0, 0, r);
    if (r[0] >= 7) {
        cpuid(7, 0, r);
        if ((r[1] & (1u << 7)) && !no_smep)
            cr4 |= CR4_SMEP;
        if ((r[1] & (1u << 20)) && !no_smap) {
            cr4 |= CR4_SMAP;
            uaccess_smap = 1;
        }
        write_cr4(cr4);
    }
    static int said;
    if (!said++)
        kprintf("rainyday: SMEP %s, SMAP %s, no-execute pages %s\n", (cr4 & CR4_SMEP) ? "on" : "off",
                (cr4 & CR4_SMAP) ? "on" : "off", nx_supported ? "on" : "off (not in this CPU)");
}

#define MSR_PAT 0x277
#define PAT_LINUX 0x0407050600070106ULL
int pat_wc;                             /* entry 1 is write-combining (mm/vm.h pte_device) */

static void pat_setup(void)
{
    uint32_t r[4];
    cpuid(1, 0, r);
    if (!(r[3] & (1u << 16)))
        return;                         /* no PAT: uncached it stays */
    wrmsr(MSR_PAT, PAT_LINUX);
    pat_wc = rdmsr(MSR_PAT) == PAT_LINUX;
}

/* (cpuinfo.c's cpu_vulnerability) */
const char *cpu_mitigation(const char *name)
{
    return strcmp(name, "meltdown") == 0 && kpti_on ? "Mitigation: PTI" : 0;
}

uint64_t vdso_sysinfo(struct proc *p)   /* (AT_SYSINFO: asm/layout.h) */
{
    return vdso_code_at(p, vdso_syscall);
}

int cpu_has_sse2(void)
{
    uint32_t r[4];
    cpuid(1, 0, r);
    return (r[3] >> 26) & 1;
}

void cpu_init(void)
{
    pat_setup();
    load_tables(0);
}

void cpu_init_ap(int cpu)
{
    if (pat_wc)
        wrmsr(MSR_PAT, PAT_LINUX);
    if (nx_supported)
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1 << 11);
    load_tables(cpu);
    cpu_protect();
}

void cpu_resume(void)                   /* the first CPU, after a sleep (its CR4 is back already) */
{
    if (pat_wc)
        wrmsr(MSR_PAT, PAT_LINUX);
    if (nx_supported)
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1 << 11);
    load_tables(0);
}

static __attribute__((noinline)) void smash(volatile uint64_t n)
{
    char b[16];
    for (uint64_t i = 0; i < n; i++)
        ((volatile char *)b)[i] = 0x41;
}

long arch_probe(int kind, uint64_t va)
{
    if (kind == 3) {                    /* a double fault: a push on a stack that is not there */
        __asm__ volatile ("movl %0, %%esp\n\tpushl $0" : : "r"(KERNEL_VMA + IMAGE_MAX + 0x1000u) : "memory");
        return 0;                       /* (not reached) */
    }
    if (kind == 2) {
        smash(48);                      /* (returns into __stack_chk_fail: a panic) */
        return 0;
    }
    if (va >= USER_TOP || !(read_cr4() & (kind == 1 ? CR4_SMEP : CR4_SMAP)))
        return -ENODEV;
    uaccess_probing = 1;
    if (kind == 1)
        ((void (*)(void))(uintptr_t)va)();
    else
        (void)*(volatile char *)(uintptr_t)va;
    uaccess_probing = 0;
    return 0;                           /* (not reached: it faulted) */
}

/* ---- exceptions ---- */

static const char *const exception_names[32] = {
    "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range",
    "invalid opcode", "device not available", "double fault", "coprocessor overrun",
    "invalid TSS", "segment not present", "stack fault", "general protection",
    "page fault", "reserved", "x87 error", "alignment check", "machine check",
    "SIMD error", "virtualization", "control protection", "reserved", "reserved",
    "reserved", "reserved", "reserved", "reserved", "hypervisor injection",
    "VMM communication", "security", "reserved",
};

#define PF_PRESENT 1
#define PF_WRITE 2
#define PF_FETCH 16                     /* an instruction fetch (told where there are no-execute pages) */

/* the signal a fault in user mode raises */
static int fault_signal(uint32_t vector)
{
    switch (vector) {
    case 0: case 16: case 19: return SIGFPE;
    case 1: case 3: return SIGTRAP;
    case 6: return SIGILL;
    case 17: return SIGBUS;
    }
    return SIGSEGV;
}

static void dump(struct trapframe *tf)
{
    int user = tf_user(tf);
    uint32_t sp = user ? tf->esp : (uint32_t)(uintptr_t)&tf->esp;
    kprintf("\ntrap %u (%s) error %#x in %s mode, cpu %d\n", tf->vector,
            tf->vector < 32 ? exception_names[tf->vector] : "interrupt", tf->error, user ? "user" : "kernel", cpu_index());
    kprintf("  eip %#010x  esp %#010x  eflags %#x  cr2 %#010x\n", tf->eip, sp, tf->eflags, (uint32_t)read_cr2());
    kprintf("  eax %#x ebx %#x ecx %#x edx %#x esi %#x edi %#x ebp %#x\n", tf->eax, tf->ebx, tf->ecx, tf->edx,
            tf->esi, tf->edi, tf->ebp);
    kprintf("  ds %#x es %#x fs %#x gs %#x\n", tf->ds & 0xFFFF, tf->es & 0xFFFF, tf->fs & 0xFFFF, tf->gs & 0xFFFF);
    if (!user) {                        /* the callers, by the frame pointers */
        kprintf("  called from");
        uint32_t bp = tf->ebp;
        for (int i = 0; i < 12 && bp >= sp && bp < sp + KSTACK_SIZE && !(bp & 3); i++) {
            const uint32_t *f = (const uint32_t *)(uintptr_t)bp;
            kprintf(" %#x", f[1]);
            bp = f[0];
        }
        kprintf("\n");
    }
}

/* on a stack of its own, in a task of its own (entry.S); where it was is in
   the CPU's task segment */
void double_fault(void);
void double_fault(void)
{
    int c = cpu_index();
    const struct tss *t = &cpu_tables[c].tss;
    kprintf("\ntrap 8 (double fault) in kernel mode, cpu %d\n  eip %#010x  esp %#010x  ebp %#010x  cr2 %#010x\n",
            c, t->eip, t->esp, t->ebp, (uint32_t)read_cr2());
    panic("double fault");
}

extern char uaccess_start[], uaccess_fault[];    /* uaccess.S: the copies that may fault */

static int in_uaccess(const struct trapframe *tf)
{
    return !tf_user(tf) && tf->eip >= (uint32_t)(uintptr_t)uaccess_start && tf->eip < (uint32_t)(uintptr_t)uaccess_fault;
}

/* a page fault with no memory for the page (as x86-64's) */
static int oom_fault(int user)
{
    if (!oom_kill())
        return 0;
    if (oom_victim(current->tgid))
        return user;
    yield();
    return 1;
}

/* the kernel touched user memory outside uaccess.S: a bug (as x86-64's) */
static int stray_user_access(struct trapframe *tf, uint32_t va)
{
    if (tf_user(tf) || in_uaccess(tf))
        return 0;
    int there = tf->error & PF_PRESENT;
    kprintf("rainyday: kernel access to user memory outside uaccess: eip %#x, address %#x%s\n",
            tf->eip, va, there ? " (a page that is there: SMAP)" : "");
    if (uaccess_probing) {
        uaccess_probing = 0;
        return 1;                       /* (a test asked for it: the process goes) */
    }
    if (uaccess_strict) {
        dump(tf);
        panic("user memory touched outside uaccess");
    }
    return there;
}

void trap(struct trapframe *tf)
{
    uint32_t vec = tf->vector, va = vec == 14 ? read_cr2() : 0;
    if (vec == 2 && smp_stopping)
        smp_stopped_here();             /* (smp_stop_others: power off, restart, panic) */
    if (vec == 2 && smp_parking) {
        smp_park_here();                /* (a sleep: kept, halted, and back after the wake) */
        return;
    }
    if (vec == 2 || vec == 18) {
        dump(tf);
        panic(vec == 2 ? "NMI" : "machine check");
    }
    if (vec >= 48 && vec < 64) {
        smp_ipi((int)vec);              /* (without the lock: its holder may be waiting) */
        return;
    }
    int user = tf_user(tf);
    if (!user && vec >= 10 && vec <= 13 && tf->eip >= (uint32_t)(uintptr_t)seg_pops &&
        tf->eip < (uint32_t)(uintptr_t)seg_pops_end) {
        tf->esp = 0;                    /* (what is being popped: no segment, then; entry.S) */
        /* what this frame saved of those not popped yet may be as stale, and
           this trap's own way out would fault on it, and so on */
        tf->gs = 0;
        if (tf->eip < (uint32_t)(uintptr_t)seg_pop_gs)
            tf->fs = 0;
        return;
    }
    if (user && current)
        acct_enter(current);            /* (waiting for the lock is the kernel's time) */
    uint64_t prof0 = kprof_on && vec != 32 ? clock_ns() : 0;    /* (not the timer's) */
    int took = !bkl_mine();             /* from user mode, or an idle CPU woken */
    if (took) {
        bkl_lock();
        if (kprof_on)
            kprof_hold(user ? current : 0, KPROF_HOLD_TRAP + (int)vec);
        ticks_catch_up();
    }
    if (user && current) {
        current->orig_nr = (uint64_t)-1;        /* not a system call */
        if (vec == 14)
            current->arch.fault_addr = va;
    }
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    int user_page = vec == 14 && va < USER_TOP;
    if (user_page && current && !stray_user_access(tf, va) &&
        (tf->error & (PF_FETCH | PF_PRESENT)) != (PF_FETCH | PF_PRESENT))
        pf = uvm_fault(current, va, (tf->error & PF_WRITE) != 0);
    if (vec >= 32 && vec < 48) {
        irq_handle((int)vec - 32, user);
    } else if (vec >= VEC_MSI0 && vec < VEC_MSI0 + NMSI) {
        msi_handle((int)vec - VEC_MSI0);
    } else if (pf == 0 || (pf == -ENOMEM && oom_fault(user))) {
        /* a user page the process may touch, now mapped; or no memory for
           it and a process killed to make room: the access goes again */
    } else if (vec == 14 && in_uaccess(tf)) {
        tf->eip = (uint32_t)(uintptr_t)uaccess_fault;  /* the copy returns -EFAULT (ticket 0024) */
    } else if (current && (user || user_page)) {
        int sig = fault_signal(vec);
        if (vec == 14 && pf == -EFAULT)
            sig = SIGBUS;               /* a file's page past its end (uvm.c), as Linux */
        struct k_sigaction *a = &current->sighand->act[sig];
        int dies = 0;
        if (user && current->tracer) {
            /* the tracer sees the fault; the signal must not be blocked or
               ignored, or the instruction would fault again unseen */
            current->sig_blocked &= ~SIGBIT(sig);
            if (a->handler == SIG_IGN)
                a->handler = SIG_DFL;
        } else if (!user || a->handler <= SIG_IGN || (current->sig_blocked & SIGBIT(sig))) {
            if (!user || kprintf_ratelimit()) {
                kprintf("rainyday: pid %d (%s): %s at eip %#x", current->pid, current->name,
                        sig == SIGSEGV ? "segmentation fault" : sig == SIGBUS && vec == 14 ? "bus error (past a file's end)" : exception_names[vec],
                        tf->eip);
                if (vec == 14)
                    kprintf(", address %#x", va);
                kprintf("\n");
            }
            dies = 1;
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = sig == SIGSEGV ? 1 : sig == SIGFPE ? 1 : sig == SIGILL ? 2 : SI_KERNEL;
        if (vec == 1)
            k.code = 2;                 /* TRAP_TRACE: a single step */
        if (vec == 14) {                /* SEGV_ACCERR for a page that is there; BUS_ADRERR */
            k.code = sig == SIGBUS ? 2 : (tf->error & PF_PRESENT) ? 2 : 1;
            k.addr = va;
        } else {
            k.addr = tf->eip;
        }
        if (dies) {
            current->siginfo[sig] = k;  /* (its core has them) */
            proc_kill_self(sig);
        }
        signal_send_info(current, sig, &k);     /* its handler runs on the way out */
    } else {
        dump(tf);
        panic("unhandled trap");
    }
    if (prof0)
        kprof_add(user ? current : 0, 100000 + (int)vec, clock_ns() - prof0);
    if (user) {
        user_return(tf);                /* (it lets the lock go) */
    } else if (took) {
        smp_kick();
        kprof_hold(0, 0);
        bkl_unlock();
    }
}

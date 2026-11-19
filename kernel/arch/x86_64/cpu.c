/* Rainyday x86-64: GDT with user segments and a TSS, IDT for the exceptions,
   SYSCALL/SYSRET setup, and the exception handler. */
#include <stdint.h>
#include "asm/layout.h"
#include "asm/trap.h"
#include "x86.h"
#include "../../kprintf.h"
#include "../../panic.h"
#include "../../proc.h"
#include "irq.h"
#include "apic.h"
#include "asm/smp.h"

struct tss {
    uint32_t reserved0;
    uint64_t rsp0, rsp1, rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

struct idt_gate {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} __attribute__((packed));

struct table_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct tss tss[MAXCPU];
static uint64_t gdt[8 + 2 * MAXCPU];
static struct idt_gate idt[256];

extern uint64_t isr_table[VEC_MSI0 + NMSI];
extern uint64_t syscall_slots[MAXCPU][2];       /* entry.S: user rsp, kernel rsp */
extern uint64_t syscall_entries[MAXCPU];

static void make_gdt(void)
{
    gdt[0] = 0;
    gdt[1] = 0;                     /* (Linux's 32-bit kernel code) */
    gdt[2] = 0x00AF9A000000FFFF;    /* KERNEL_CS: 64-bit code, DPL 0 */
    gdt[3] = 0x00CF92000000FFFF;    /* KERNEL_DS: data, DPL 0 */
    gdt[4] = 0x00CFFA000000FFFF;    /* USER32_CS: 32-bit code, DPL 3 */
    gdt[5] = 0x00CFF2000000FFFF;    /* USER_DS:   data, DPL 3 */
    gdt[6] = 0x00AFFA000000FFFF;    /* USER_CS:   64-bit code, DPL 3 */
    gdt[7] = 0;
    /* TSS_SEL + 16 * cpu: 16-byte system descriptors, type 9 (available
       64-bit TSS), one per CPU */
    for (int i = 0; i < MAXCPU; i++) {
        uint64_t base = (uint64_t)&tss[i];
        uint64_t limit = sizeof tss[i] - 1;
        tss[i].iomap_base = sizeof tss[i];      /* no I/O permission bitmap */
        gdt[8 + 2 * i] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40)
                       | (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
        gdt[9 + 2 * i] = base >> 32;
    }
}

static void load_gdt(int cpu)
{
    uint16_t tsel = (uint16_t)(TSS_SEL + 16 * cpu);
    struct table_ptr ptr = { sizeof gdt - 1, (uint64_t)gdt };
    __asm__ volatile ("lgdt %0" : : "m"(ptr));
    /* reload CS through a far return, then the data segments and TR */
    __asm__ volatile (
        "pushq %[cs]\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "movw %[ds], %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "movw %[tss], %%ax\n\t"
        "ltr %%ax"
        : : [cs] "i"(KERNEL_CS), [ds] "i"(KERNEL_DS), [tss] "r"(tsel)
        : "rax", "memory");
}

static void set_gate(int n, uint64_t handler)
{
    idt[n].offset_low  = handler & 0xFFFF;
    idt[n].selector    = KERNEL_CS;
    idt[n].ist         = 0;
    idt[n].type_attr   = 0x8E;      /* present, DPL 0, 64-bit interrupt gate */
    idt[n].offset_mid  = (handler >> 16) & 0xFFFF;
    idt[n].offset_high = handler >> 32;
    idt[n].zero        = 0;
}

static void load_idt(void)
{
    for (int i = 0; i < VEC_MSI0 + NMSI; i++)
        set_gate(i, isr_table[i]);
    idt[3].type_attr = 0xEE;            /* int3 and into: user mode may raise them */
    idt[4].type_attr = 0xEE;
    struct table_ptr ptr = { sizeof idt - 1, (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(ptr));
}

static void init_syscall(int cpu)
{
    uint64_t efer = rdmsr(MSR_EFER) | 1;   /* SCE (boot.S sets it too) */
    if (nx_supported)
        efer |= 1 << 11;                /* NXE: PTE_NX means no execute (vm.c) */
    wrmsr(MSR_EFER, efer);
    wrmsr(MSR_STAR, ((uint64_t)USER32_CS << 48) | ((uint64_t)KERNEL_CS << 32));
    wrmsr(MSR_LSTAR, syscall_entries[cpu]);
    /* clear on entry: IF, TF, DF, AC */
    wrmsr(MSR_FMASK, (1 << 9) | (1 << 8) | (1 << 10) | (3 << 12) | (1 << 14) | (1 << 18));
    /* (IF, TF, DF, IOPL, NT, AC: Linux's. NT left set would make the iretq
       back to the program fault in the kernel: ticket 0021) */
}

void cpu_init(void)
{
    vm_detect_nx();
    make_gdt();
    load_gdt(0);
    load_idt();
    init_syscall(0);
}

/* another CPU, number cpu: the same tables, its own TSS and syscall entry */
void cpu_init_ap(int cpu)
{
    load_gdt(cpu);
    struct table_ptr ptr = { sizeof idt - 1, (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(ptr));
    init_syscall(cpu);
}

/* The stack the CPU switches to on a trap from user mode (TSS.rsp0) and the
   one syscall_entry switches to: the current process's kernel stack. */
void cpu_set_kernel_stack(uint64_t top)
{
    int i = cpu_index();
    tss[i].rsp0 = top;
    syscall_slots[i][1] = top;
}

static const char *const exception_names[32] = {
    "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range",
    "invalid opcode", "device not available", "double fault", "coprocessor overrun",
    "invalid TSS", "segment not present", "stack fault", "general protection",
    "page fault", "reserved", "x87 error", "alignment check", "machine check",
    "SIMD error", "virtualization", "control protection", "reserved", "reserved",
    "reserved", "reserved", "reserved", "reserved", "hypervisor injection",
    "VMM communication", "security", "reserved",
};

#define PF_WRITE 2

/* the signal a fault in user mode raises */
static int fault_signal(uint64_t vector)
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
    const char *name = tf->vector < 32 ? exception_names[tf->vector] : "interrupt";
    kprintf("\ntrap %llu (%s) error %#llx in %s mode\n", tf->vector, name, tf->error,
            (tf->cs & 3) ? "user" : "kernel");
    kprintf("  rip %#018llx  rsp %#018llx  rflags %#llx\n", tf->rip, tf->rsp, tf->rflags);
    if (tf->vector == 14)
        kprintf("  cr2 %#018llx\n", read_cr2());
    kprintf("  rax %#llx rbx %#llx rcx %#llx rdx %#llx\n", tf->rax, tf->rbx, tf->rcx, tf->rdx);
    kprintf("  rsi %#llx rdi %#llx rbp %#llx\n", tf->rsi, tf->rdi, tf->rbp);
}


extern char uaccess_start[], uaccess_fault[];    /* uaccess.S: the copies that may fault */
void trap(struct trapframe *tf)
{
    if (tf->vector >= 48 && tf->vector < 64) {
        smp_ipi((int)tf->vector);       /* (without the lock: its holder may be waiting) */
        return;
    }
    int user = (tf->cs & 3) != 0;
    if (user && current)
        acct_enter(current);            /* (waiting for the lock is the kernel's time) */
    int took = !bkl_mine();             /* from user mode, or an idle CPU woken */
    if (took) {
        bkl_lock();
        ticks_catch_up();
    }
    if (user && current) {
        current->orig_nr = (uint64_t)-1;      /* not a syscall */
    }
    if (tf->vector >= 32 && tf->vector < 48) {
        irq_handle((int)tf->vector - 32, user);
    } else if (tf->vector >= VEC_MSI0 && tf->vector < VEC_MSI0 + NMSI) {
        msi_handle((int)tf->vector - VEC_MSI0);
    } else if (tf->vector == 14 && current && read_cr2() < USER_TOP &&
               uvm_fault(current, read_cr2(), (tf->error & PF_WRITE) != 0) == 0) {
        /* a user page the process may touch, now mapped (the kernel takes
           these too, when a syscall uses a user buffer) */
    } else if (!user && tf->vector == 14 && tf->rip >= (uint64_t)(unsigned long)uaccess_start &&
               tf->rip < (uint64_t)(unsigned long)uaccess_fault) {
        /* a copy to or from user memory (uaccess.S) that cannot be made:
           the copy returns -EFAULT, the process lives on (ticket 0024) */
        tf->rip = (uint64_t)(unsigned long)uaccess_fault;
    } else if (current && (user || (tf->vector == 14 && read_cr2() < USER_TOP))) {
        int sig = fault_signal(tf->vector);
        struct k_sigaction *a = &current->sighand->act[sig];
        if (user && current->tracer) {
            /* the tracer sees the fault; the signal must not be blocked or
               ignored, or the instruction would fault again unseen */
            current->sig_blocked &= ~SIGBIT(sig);
            if (a->handler == SIG_IGN)
                a->handler = SIG_DFL;
        } else if (!user || a->handler <= SIG_IGN || (current->sig_blocked & SIGBIT(sig))) {
            kprintf("rainyday: pid %d (%s): %s at rip %#llx", current->pid, current->name,
                    sig == SIGSEGV ? "segmentation fault" : exception_names[tf->vector],
                    tf->rip);
            if (tf->vector == 14)
                kprintf(", address %#llx", read_cr2());
            kprintf("\n");
            proc_kill_self(sig);
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = sig == SIGSEGV ? 1 : sig == SIGFPE ? 1 : sig == SIGILL ? 2 : SI_KERNEL;
        if (tf->vector == 1)
            k.code = 2;                 /* TRAP_TRACE: a single step */
        if (tf->vector == 14) {         /* SEGV_ACCERR for a page that is there */
            k.code = (tf->error & 1) ? 2 : 1;
            k.addr = read_cr2();
        } else {
            k.addr = tf->rip;
        }
        signal_send_info(current, sig, &k);     /* its handler runs on the way out */
    } else {
        dump(tf);
        panic("unhandled trap");
    }
    if (user) {
        user_return(tf);                /* (it lets the lock go) */
    } else if (took) {
        smp_kick();
        bkl_unlock();
    }
}

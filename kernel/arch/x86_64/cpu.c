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
#include "../../kprof.h"
#include "tsc.h"
#include "apic.h"
#include "asm/smp.h"
#include "../../uaccess.h"
#include "../../rulsw.h"
#include "../../lib/string.h"
#include "../../errno.h"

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

/* KPTI (0163): what the CPU reads on its way in from user mode, before
   the kernel's page tables are back, is mapped in the user's tables too,
   each in pages of its own (nothing else of the kernel's shares them):
   entry.S's kpti_area (a page per CPU: its syscall slots, kernel CR3, the
   TSS, the entry stack), the GDT and IDT (kpti_tables), the IST stacks,
   and entry.S's code. vm.c builds that mapping (kpti_build). */
extern uint8_t kpti_area[MAXCPU][4096];
#define KPTI_AREA_TSS 64
#define KPTI_ON_BYTE  40                /* (CPU 0's page: entry.S's KPTI_ON, KPTI_MDS) */
#define KPTI_MDS_BYTE 41
#define cpu_mds_clear (kpti_area[0][KPTI_MDS_BYTE])
#define tss(i) ((struct tss *)&kpti_area[i][KPTI_AREA_TSS])

/* NMI, double fault, machine check: each on a stack of its own per CPU
   (the TSS's IST 1-3), so a double fault from a kernel stack that ran out,
   or an NMI on a broken stack, still gets to say so (ticket 0030). They
   only panic (trap): nothing sleeps or switches on these stacks. */
#define IST_SIZE 4096
uint8_t ist_stack[MAXCPU][3][IST_SIZE] __attribute__((aligned(4096)));
/* a GDT per CPU (0201): the same descriptors in each, and the running
   thread's three TLS slots (set_thread_area) after the TSS descriptors */
#define GDT_N (GDT_TLS + 3)
struct kpti_tables {
    struct idt_gate idt[256];
    uint64_t gdts[MAXCPU][GDT_N];
} __attribute__((aligned(4096)));
struct kpti_tables kpti_tables;
const uint64_t kpti_tables_size = sizeof(struct kpti_tables);
const uint64_t cpu_gdt_size = sizeof kpti_tables.gdts[0];
#define gdt (kpti_tables.gdts[0])        /* (made here, copied to the others) */
#define idt (kpti_tables.idt)

extern uint64_t isr_table[VEC_MSI0 + NMSI];
#define syscall_slot(i, k) (((uint64_t *)kpti_area[i])[k])  /* 0: the user's rsp, 1: the kernel stack, 2: kernel CR3 */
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
        uint64_t base = (uint64_t)tss(i);
        uint64_t limit = sizeof(struct tss) - 1;
        tss(i)->iomap_base = sizeof(struct tss);    /* no I/O permission bitmap */
        for (int k = 0; k < 3; k++)
            tss(i)->ist[k] = (uint64_t)&ist_stack[i][k][IST_SIZE];
        gdt[8 + 2 * i] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40)
                       | (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
        gdt[9 + 2 * i] = base >> 32;
    }
    for (int k = 0; k < 3; k++)
        gdt[GDT_TLS + k] = 0;
    for (int c = 1; c < MAXCPU; c++)
        memcpy(kpti_tables.gdts[c], gdt, sizeof gdt);
}

/* the running thread's TLS descriptors into this CPU's GDT (a selector
   loaded from them afterwards takes them up) */
void cpu_load_tls(const uint64_t tls[3])
{
    uint64_t *g = kpti_tables.gdts[cpu_index()];
    for (int k = 0; k < 3; k++)
        g[GDT_TLS + k] = tls[k];
}

static void load_gdt(int cpu)
{
    uint16_t tsel = (uint16_t)(TSS_SEL + 16 * cpu);
    struct table_ptr ptr = { sizeof gdt - 1, (uint64_t)kpti_tables.gdts[cpu] };
    /* its TSS not busy (ltr faults on a busy one): a CPU started a second
       time, after a suspend or a hibernation that did not go through */
    kpti_tables.gdts[cpu][8 + 2 * cpu] &= ~(2ULL << 40);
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
    idt[2].ist = 1;                     /* NMI, #DF, #MC: their own stacks */
    idt[8].ist = 2;
    idt[18].ist = 3;
    idt[3].type_attr = 0xEE;            /* int3 and into: user mode may raise them */
    idt[4].type_attr = 0xEE;
    struct table_ptr ptr = { sizeof idt - 1, (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(ptr));
}

/* CR0.WP on every CPU (boot.S sets it on the first; the others copy its
   CR0; a resume or a loader could leave it off): without it the kernel's
   writes for a program ignore read-only pages, and copy on write with
   them (ticket 0109) */
static void ensure_wp(int cpu)
{
    uint64_t cr0 = read_cr0();
    if (!(cr0 & (1 << 16))) {
        __asm__ volatile ("movq %0, %%cr0" : : "r"(cr0 | (1 << 16)) : "memory");
        kprintf("cpu%d: CR0.WP was off: on now\n", cpu);
    }
}

static void init_syscall(int cpu)
{
    ensure_wp(cpu);
    uint64_t efer = rdmsr(MSR_EFER) | 1;   /* SCE (boot.S sets it too) */
    if (nx_supported)
        efer |= 1 << 11;                /* NXE: PTE_NX means no execute (vm.c) */
    wrmsr(MSR_EFER, efer);
    wrmsr(MSR_STAR, ((uint64_t)USER32_CS << 48) | ((uint64_t)KERNEL_CS << 32));
    wrmsr(MSR_LSTAR, syscall_entries[cpu]);
    extern char syscall32_ignore[];
    wrmsr(MSR_CSTAR, (uint64_t)syscall32_ignore);  /* (32-bit code's SYSCALL: -ENOSYS) */
    /* clear on entry: IF, TF, DF, AC */
    wrmsr(MSR_FMASK, (1 << 9) | (1 << 8) | (1 << 10) | (3 << 12) | (1 << 14) | (1 << 18));
    /* (IF, TF, DF, IOPL, NT, AC: Linux's. NT left set would make the iretq
       back to the program fault in the kernel: ticket 0021) */
}

/* SMEP: the kernel never runs code in a user page. SMAP: the kernel never
   reads or writes a user page but in uaccess.S, between its stac and clac
   (ticket 0030). Each when the CPU has it (CPUID 7: EBX bits 7 and 20);
   nosmep, nosmap on the command line leave them off (cpu_protect_param).
   (uaccess_smap: uaccess.S's and entry.S's stac and clac run only then:
   on a CPU without SMAP they would be invalid opcodes.)
   On every CPU: the trampoline does not carry these CR4 bits. */
extern uint8_t uaccess_smap;
extern uint8_t mem_erms;                /* memcpy.S, uaccess.S: rep movsb is fast (CPUID 7: EBX bit 9) */
#define CR4_SMEP (1UL << 20)
#define CR4_SMAP (1UL << 21)
static int no_smep, no_smap;
static int idle_halt_only;              /* idle=halt: hlt only, no MWAIT C-states */
/* MDS/TAA (0163): the CPU's fill, store and load-port buffers cleared by
   VERW (with a memory operand) on each way back to user mode and before
   each VM entry (entry.S, vmx_entry.S), on a CPU that has the flaw and
   microcode that says MD_CLEAR (CPUID 7 EDX bit 10), as Linux's default.
   mds=off or mitigations=off leave it off; mds=force turns it on whatever
   the CPU says (a test of these paths: VERW is old, without the microcode
   it only checks the selector). */
static int no_mds, force_mds;
static int no_v2, no_v2_user;           /* spectre_v2=off (or nospectre_v2, mitigations=off), spectre_v2_user=off */
int cpu_ibpb_on;                        /* IBPB there (Intel's SPEC_CTRL, AMD's IBPB bit) and wanted */
static int cr3_bench;                   /* cr3bench: KPTI's cost measured at boot (0163, step 0) */
static int pti_want;                    /* pti=on (default off for now: 0163) */
int cpu_pti_wanted(void) { return pti_want; }
static int no_pcid;                     /* nopcid: KPTI without PCID */
int cpu_nopcid(void) { return no_pcid; }

/* KPTI's step 0 (0163): what a CR3 switch costs on this CPU, as KPTI would
   pay it twice per system call. 1000 writes of the current CR3, each
   followed by a touch of 64 pages (the TLB's refill: the kernel maps
   nothing global, so a flush loses its own entries too), timed by the TSC;
   then the same with PCID and the no-flush bit (63), CR4.PCIDE on for the
   while (the boot CPU, interrupts off, CR3's PCID 0). Cycles per write. */
static uint8_t cr3_pages[64 * 4096] __attribute__((aligned(4096)));
static inline uint64_t tsc_now(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}
static uint64_t cr3_round(uint64_t cr3, int touch)
{
    uint64_t t0 = tsc_now();
    for (int i = 0; i < 1000; i++) {
        write_cr3(cr3);
        if (touch)
            for (int p = 0; p < 64; p++)
                ((volatile uint8_t *)cr3_pages)[p * 4096]++;
    }
    return (tsc_now() - t0) / 1000;
}
static void cr3_measure(void)
{
    uint64_t cr3 = read_cr3(), touch_only;
    uint64_t t0 = tsc_now();
    for (int i = 0; i < 1000; i++)
        for (int p = 0; p < 64; p++)
            ((volatile uint8_t *)cr3_pages)[p * 4096]++;
    touch_only = (tsc_now() - t0) / 1000;
    uint64_t flush = cr3_round(cr3, 0), flush_t = cr3_round(cr3, 1);
    uint32_t r[4];
    cpuid(1, 0, r);
    if (!(r[2] & (1u << 17)) || (cr3 & 0xFFF)) {
        kprintf("cr3bench: write %llu cycles, write + 64 page touches %llu (the touches alone %llu); no PCID\n",
                (unsigned long long)flush, (unsigned long long)flush_t, (unsigned long long)touch_only);
        return;
    }
    uint64_t cr4 = read_cr4();
    write_cr4(cr4 | (1ul << 17));
    uint64_t keep = cr3_round(cr3 | (1ul << 63), 0), keep_t = cr3_round(cr3 | (1ul << 63), 1);
    write_cr3(cr3);                     /* (a flush, then PCIDE off again: CR3's PCID is 0) */
    write_cr4(cr4);
    kprintf("cr3bench: write %llu cycles, write + 64 page touches %llu (the touches alone %llu); "
            "PCID no-flush write %llu, + touches %llu\n",
            (unsigned long long)flush, (unsigned long long)flush_t, (unsigned long long)touch_only,
            (unsigned long long)keep, (unsigned long long)keep_t);
}

int cpu_protect_param(const char *w)
{
    if (strcmp(w, "nosmep") == 0)
        no_smep = 1;
    else if (strcmp(w, "nosmap") == 0)
        no_smap = 1;
    else if (strcmp(w, "idle=halt") == 0)
        idle_halt_only = 1;
    else if (strcmp(w, "mds=off") == 0)
        no_mds = 1;
    else if (strcmp(w, "mitigations=off") == 0)
        no_mds = 1, pti_want = 0, no_v2 = 1;
    else if (strcmp(w, "spectre_v2=off") == 0 || strcmp(w, "nospectre_v2") == 0)
        no_v2 = 1;
    else if (strcmp(w, "spectre_v2_user=off") == 0)
        no_v2_user = 1;
    else if (strcmp(w, "mds=force") == 0)
        force_mds = 1;
    else if (strcmp(w, "cr3bench") == 0)
        cr3_bench = 1;
    else if (strcmp(w, "pti=on") == 0)
        pti_want = 1;
    else if (strcmp(w, "pti=off") == 0 || strcmp(w, "nopti") == 0)
        pti_want = 0;
    else if (strcmp(w, "nopcid") == 0)
        no_pcid = 1;
    else
        return 0;
    return 1;
}

int cpu_crc32c;                         /* the crc32 instruction (SSE4.2; asm/cpu.h) */

/* The clock an Intel CPU runs at is the OS's to ask for: IA32_PERF_CTL
   (0x199) takes a ratio of the bus clock. Nobody asking, it stays where
   the firmware left it (the NUC: some 20% below Alpine, which asks for
   the most). Each CPU asks for its highest: the 1-core turbo ratio
   (MSR_TURBO_RATIO_LIMIT, 0x1AD) when turbo is there and not switched
   off (IA32_MISC_ENABLE bit 38), else the highest without (PLATFORM_INFO,
   0xCE). The CPU lowers it itself when hot or more cores are busy; idle
   CPUs halt. Only on Intel family 6 with Enhanced SpeedStep (CPUID 1 ECX
   bit 7), not under a hypervisor (whose MSRs may fault). Leaf 6 EAX bit
   7 (HWP, Skylake on) would be the better interface: not used yet. */
#define MSR_PLATFORM_INFO   0xCE
#define MSR_APERF           0xE8
#define MSR_MPERF           0xE7
#define MSR_PERF_STATUS     0x198
#define MSR_PERF_CTL        0x199
#define MSR_MISC_ENABLE     0x1A0
#define MSR_TURBO_RATIO     0x1AD
static uint32_t perf_ratio;             /* what each CPU asks for (0: not ours to ask) */

static uint64_t perf_effective_mhz(void)        /* APERF/MPERF over a short busy spell */
{
    uint64_t base = (rdmsr(MSR_PLATFORM_INFO) >> 8) & 0xFF;
    uint64_t a0 = rdmsr(MSR_APERF), m0 = rdmsr(MSR_MPERF);
    for (volatile uint32_t i = 0; i < 20000000u; i++)
        ;
    uint64_t a = rdmsr(MSR_APERF) - a0, m = rdmsr(MSR_MPERF) - m0;
    return m ? base * 100 * a / m : 0;
}

/* IBPB (0163: Spectre v2): the indirect branch predictions one program
   trained cannot steer another's. At a switch to another user's process
   (its euid not the last one's on this CPU), or to or from a process that
   is not dumpable (setuid programs, those that asked), and when another
   vCPU's VMCS is loaded (kvm.c). Linux's "conditional", with a user change
   counted too: thousands of cycles, but only on those switches. */
#define MSR_PRED_CMD 0x49
static uint32_t ibpb_uid[MAXCPU];
static uint8_t ibpb_nodump[MAXCPU], ibpb_seen[MAXCPU];

void cpu_ibpb(void)
{
    if (cpu_ibpb_on)
        wrmsr(MSR_PRED_CMD, 1);
}

void cpu_ibpb_switch(const struct proc *p)
{
    if (kernel_retpolines && !no_v2)
        cpu_rsb_fill();                 /* (each switch: the last one's return addresses gone) */
    if (!cpu_ibpb_on || !p->mm)
        return;                         /* (a kernel thread: no user branches) */
    int c = cpu_index();
    int nodump = p->dumpable != 1;
    if (ibpb_seen[c] && (ibpb_uid[c] != p->euid || nodump || ibpb_nodump[c]))
        wrmsr(MSR_PRED_CMD, 1);
    ibpb_seen[c] = 1;
    ibpb_uid[c] = p->euid;
    ibpb_nodump[c] = (uint8_t)nodump;
}

/* what the kernel does about a flaw (cpuinfo.c's cpu_vulnerability): Linux's text, or 0 */
const char *cpu_mitigation(const char *name)
{
    if (!strcmp(name, "meltdown") && kpti_area[0][KPTI_ON_BYTE])
        return "Mitigation: PTI";
    if (!strcmp(name, "mds") && cpu_mds_clear)
        return "Mitigation: Clear CPU buffers; SMT vulnerable";
    if (!strcmp(name, "spectre_v2")) {   /* (Linux's text; without retpolines the kernel's own branches are open) */
        if (no_v2)
            return 0;
        if (kernel_retpolines)
            return cpu_ibpb_on ? "Mitigation: Retpolines; IBPB: conditional; RSB filling" : "Mitigation: Retpolines; RSB filling";
        return cpu_ibpb_on ? "Vulnerable; IBPB: conditional" : 0;
    }
    if (!strcmp(name, "spectre_v1"))  /* (0163: user pointers masked in uaccess.c, the user-indexed tables by
                                         array_index_nospec; no SWAPGS anywhere, so no barrier is needed for it) */
        return "Mitigation: usercopy/swapgs barriers and __user pointer sanitization";
    return 0;
}

static void cpu_perf(void)
{
    static int checked;
    uint32_t r[4];
    if (!checked) {
        checked = 1;
        cpuid(0, 0, r);
        int intel = r[1] == 0x756E6547 && r[3] == 0x49656E69 && r[2] == 0x6C65746E;  /* GenuineIntel */
        uint32_t maxleaf = r[0];
        cpuid(1, 0, r);
        uint32_t family = (r[0] >> 8) & 0xF;
        if (!intel || family != 6 || !(r[2] & (1u << 7)) || (r[2] & (1u << 31)) || maxleaf < 6)
            return;
        uint64_t misc = rdmsr(MSR_MISC_ENABLE);
        if (!(misc & (1ull << 16)))
            return;                     /* (SpeedStep off by the firmware: its choice) */
        uint32_t base = (uint32_t)(rdmsr(MSR_PLATFORM_INFO) >> 8) & 0xFF;
        cpuid(6, 0, r);
        int turbo = (r[0] & 2) && !(misc & (1ull << 38));
        uint32_t top = turbo ? (uint32_t)(rdmsr(MSR_TURBO_RATIO) & 0xFF) : base;
        if (top < base)
            top = base;
        if (!base)
            return;
        uint64_t before = perf_effective_mhz();
        uint32_t was = (uint32_t)(rdmsr(MSR_PERF_STATUS) >> 8) & 0xFF;
        perf_ratio = top;
        wrmsr(MSR_PERF_CTL, (uint64_t)top << 8);
        kprintf("rainyday: cpu clock: asked for %u MHz (%s; base %u MHz); it ran at ratio %u, ~%llu MHz, now ~%llu MHz\n",
                top * 100, turbo ? "turbo" : "no turbo", base * 100, was,
                (unsigned long long)before, (unsigned long long)perf_effective_mhz());
        return;
    }
    if (perf_ratio)
        wrmsr(MSR_PERF_CTL, (uint64_t)perf_ratio << 8);
}

/* Idle: hlt is C1, where the core still counts as busy, so the other core
   cannot turbo past the two-core ratio (the NUC's i5-5250U: 2.5 GHz, not
   2.7; Alpine with C1 and C1E only runs at 2.5 as well; with up to C3, at 2.7).
   On Intel, MWAIT into C3 (hint 0x10) frees the turbo bins. Only when
   CPUID says it is safe: MONITOR/MWAIT with C3 sub-states (leaf 5 EDX
   bits 8-11), an invariant TSC (0x80000007 EDX bit 8: the clock keeps counting) and
   ARAT (leaf 6 EAX bit 2: the APIC timer, the tick, keeps running);
   not under a hypervisor. C3 takes ~40 us to leave: a CPU whose idle
   spells have been short (I/O at full rate) stays in C1, as a governor
   would. idle=halt on the command line: hlt only. */
#define IDLE_DEEP_HINT 0x10
static int idle_deep;                   /* MWAIT C3 allowed */
static uint64_t idle_per_us;            /* TSC cycles a microsecond */
static uint64_t idle_avg[MAXCPU];       /* each CPU's recent idle spell, TSC cycles (an average) */
static uint8_t idle_line[MAXCPU][64] __attribute__((aligned(64)));  /* what MONITOR watches */

static void idle_setup(void)
{
    uint32_t r[4];
    cpuid(0, 0, r);
    int intel = r[1] == 0x756E6547 && r[3] == 0x49656E69 && r[2] == 0x6C65746E;
    uint32_t maxleaf = r[0];
    cpuid(1, 0, r);
    if (idle_halt_only || !intel || maxleaf < 6 || !(r[2] & (1u << 3)) || (r[2] & (1u << 31)))
        return;
    cpuid(5, 0, r);
    if (!(r[2] & 1) || !((r[3] >> 8) & 0xF))
        return;                         /* (no C3 sub-state named) */
    cpuid(6, 0, r);
    if (!(r[0] & (1u << 2)))
        return;                         /* (no ARAT: the tick would stop) */
    cpuid(0x80000000, 0, r);
    if (r[0] < 0x80000007)
        return;
    cpuid(0x80000007, 0, r);
    if (!(r[3] & (1u << 8)))
        return;                         /* (the TSC stops in C3: the clock would) */
    uint64_t hz = tsc_rate();
    if (!hz)
        return;
    idle_per_us = hz / 1000000;
    idle_deep = 1;
    kprintf("rainyday: idle: MWAIT C3 (hint %#x) for spells over %d us (five times its exit), else hlt\n",
            IDLE_DEEP_HINT, idle_deep_us);
}

void cpu_idle_wait(void)
{
    int i = cpu_index();
    if (!idle_deep || idle_avg[i] < (uint64_t)idle_deep_us * idle_per_us) {
        uint64_t t0 = idle_deep ? cycles() : 0;
        __asm__ volatile ("sti\n\thlt\n\tcli" : : : "memory");
        if (idle_deep)
            idle_avg[i] = (idle_avg[i] * 3 + (cycles() - t0)) / 4;
        return;
    }
    uint64_t t0 = cycles();
    /* MONITOR a line of our own (any interrupt ends the wait: an IPI, the
       tick); sti's one-instruction shadow keeps one from coming between
       sti and mwait unseen */
    __asm__ volatile (".byte 0x0f, 0x01, 0xc8" : : "a"(idle_line[i]), "c"(0), "d"(0) : "memory");
    __asm__ volatile ("sti\n\t.byte 0x0f, 0x01, 0xc9\n\tcli" : : "a"(IDLE_DEEP_HINT), "c"(0) : "memory");
    idle_avg[i] = (idle_avg[i] * 3 + (cycles() - t0)) / 4;
}

void cpu_protect(void)
{
    static int idle_checked;
    if (!idle_checked++)
        idle_setup();
    cpu_perf();                         /* (each CPU, and again after S3) */
    uint32_t r[4];
    cpuid(1, 0, r);
    cpu_crc32c = (r[2] >> 20) & 1;
    cpuid(0, 0, r);
    if (r[0] < 7)
        return;
    cpuid(7, 0, r);
    uint64_t cr4 = read_cr4();
    if ((r[1] & (1u << 7)) && !no_smep)
        cr4 |= CR4_SMEP;
    if ((r[1] & (1u << 20)) && !no_smap) {
        cr4 |= CR4_SMAP;
        uaccess_smap = 1;
    }
    mem_erms = r[1] >> 9 & 1;
    write_cr4(cr4);
    if (force_mds || ((r[3] & (1u << 10)) && !no_mds && !strncmp(cpu_vulnerability("mds"), "Vulnerable", 10)))
        cpu_mds_clear = 1;              /* (the boot CPU decides; the others follow it) */
    if (!no_v2 && !no_v2_user && cpu_index() == 0) {
        int ibpb = (r[3] >> 26) & 1;    /* (Intel: IBRS and IBPB, IA32_SPEC_CTRL and IA32_PRED_CMD) */
        uint32_t e[4];
        cpuid(0x80000000u, 0, e);
        if (e[0] >= 0x80000008u) {
            cpuid(0x80000008u, 0, e);
            ibpb |= (e[1] >> 12) & 1;   /* (AMD's IBPB) */
        }
        const char *v = cpu_vulnerability("spectre_v2");
        cpu_ibpb_on = ibpb && v && strncmp(v, "Not affected", 12);
    }
    static int said;
    if (!said++) {
        kprintf("rainyday: SMEP %s, SMAP %s\n", (cr4 & CR4_SMEP) ? "on" : "off", (cr4 & CR4_SMAP) ? "on" : "off");
        if (cr3_bench)
            cr3_measure();
        /* VT-x as the firmware left it: IA32_FEATURE_CONTROL (0x3a; only
           there when CPUID says VMX): bit 0 lock, bit 2 VMX outside SMX */
        cpuid(1, 0, r);
        if (r[2] & (1u << 5)) {
            uint64_t fc = rdmsr(0x3a);
            kprintf("rainyday: VT-x: IA32_FEATURE_CONTROL %#llx: %s\n", (unsigned long long)fc,
                    (fc & 5) == 5 ? "enabled by the firmware" :
                    (fc & 1) ? "disabled by the firmware (locked)" : "not locked (the firmware left it open)");
        } else {
            kprintf("rainyday: VT-x: not offered by the CPU\n");
        }
    }
}

/* selftest.probe (uaccess.h): the kernel touches a user address the way
   a bug would. With the protection on it faults, and the process that
   asked is killed (stray_user_access); never runs user code without SMEP */
/* sixteen bytes on the stack, n written: past them is the canary */
static __attribute__((noinline)) void smash(volatile uint64_t n)
{
    char b[16];
    for (uint64_t i = 0; i < n; i++)
        ((volatile char *)b)[i] = 0x41;
}

long arch_probe(int kind, uint64_t va)
{
    if (kind == 3) {                    /* a double fault: a push on a non-canonical stack */
        __asm__ volatile("mov %0, %%rsp\n\tpushq $0" : : "r"(0xDEAD000000000000ull) : "memory");
        return 0;                       /* (not reached) */
    }
    if (kind == 2) {
#ifdef __SSP_STRONG__
        smash(48);                      /* (returns into __stack_chk_fail: a panic) */
        return 0;
#else
        return -19;                     /* no stack protector in this build: it would
                                           overwrite a real return address */
#endif
    }
    int smep = kind == 1;
    uint64_t cr4 = read_cr4();
    if (va >= USER_TOP || !(cr4 & (smep ? CR4_SMEP : CR4_SMAP)))
        return -19;                     /* -ENODEV */
    uaccess_probing = 1;
    if (smep)
        ((void (*)(void))(unsigned long)va)();
    else
        (void)*(volatile char *)(unsigned long)va;
    uaccess_probing = 0;
    return 0;                           /* (not reached: it faulted) */
}

/* The PAT as Linux sets it: entries 0-3 WB, WC, UC-, UC (4-7 WB, WP, UC-,
   WT; PTE bit 7 picks those, unused here). Only entry 1 changes from the
   reset value (WT to WC), and nothing maps with PWT alone before this
   runs (ioremap and device mappings use PCD|PWT), so no cache flush is
   needed. Each CPU's the same (SDM 11.12.4). */
#define MSR_PAT 0x277
#define PAT_LINUX 0x0407050600070106UL
int pat_wc;                             /* entry 1 is write-combining (mm/vm.h pte_device) */

static void pat_setup(void)
{
    uint32_t a, b, c, d;
    __asm__ volatile ("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 16)))
        return;                         /* no PAT: uncached it stays */
    wrmsr(MSR_PAT, PAT_LINUX);
    pat_wc = rdmsr(MSR_PAT) == PAT_LINUX;
}

void cpu_init(void)
{
    pat_setup();
    vm_detect_nx();
    make_gdt();
    load_gdt(0);
    load_idt();
    init_syscall(0);
}



/* the boot CPU back from S3 (suspend.c): its tables, the TSS's busy bit
   cleared first (ltr faults on a busy one), the MSRs the reset cleared */
void cpu_resume(void)
{
    if (pat_wc)
        wrmsr(MSR_PAT, PAT_LINUX);
    make_gdt();
    load_gdt(0);
    struct table_ptr ptr = { sizeof idt - 1, (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(ptr));
    init_syscall(0);
    steal_init(0);
    cpu_perf();                         /* (the reset forgot the clock asked for) */
}

/* another CPU, number cpu: the same tables, its own TSS and syscall entry */
void cpu_init_ap(int cpu)
{
    if (pat_wc)
        wrmsr(MSR_PAT, PAT_LINUX);      /* (the same as the first CPU's) */
    load_gdt(cpu);
    struct table_ptr ptr = { sizeof idt - 1, (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(ptr));
    init_syscall(cpu);
    steal_init(cpu);
    cpu_protect();
}

/* The stack the CPU switches to on a trap from user mode (TSS.rsp0) and the
   one syscall_entry switches to: the current process's kernel stack. */
void cpu_set_kernel_stack(uint64_t top)
{
    int i = cpu_index();
    /* (KPTI: the CPU arrives on its entry stack, and entry.S moves the
       frame here) */
    tss(i)->rsp0 = kpti_area[0][KPTI_ON_BYTE] ? (uint64_t)&kpti_area[i][4096] : top;
    syscall_slot(i, 1) = top;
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

#define PF_PRESENT 1
#define PF_WRITE 2
#define PF_FETCH 16                     /* an instruction fetch (an NX page: ticket 0061) */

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

/* the kernel touched user memory outside uaccess.S: a bug (every user
   access goes through the copies: ticket 0024). With uaccess.strict=1 a
   panic, to be found; else said, and a page that is there (SMAP refused
   it: mapping it would not help, it would fault again) kills the process,
   a page that is not is mapped as before */
/* a page fault with no memory for the page: 1, handled (the access goes
   again once a process killed for it is gone; or this process is the one,
   and dies on the way out); 0: as a bad access (nobody to kill; or the
   kernel's copy for a process being killed: -EFAULT, so its call ends) */
static int oom_fault(int user)
{
    if (!oom_kill())
        return 0;
    if (oom_victim(current->tgid))
        return user;
    yield();
    return 1;
}

static int stray_user_access(struct trapframe *tf)
{
    if (tf->vector != 14 || (tf->cs & 3) || read_cr2() >= USER_TOP ||
        (tf->rip >= (uint64_t)(unsigned long)uaccess_start && tf->rip < (uint64_t)(unsigned long)uaccess_fault))
        return 0;
    kprintf("rainyday: kernel access to user memory outside uaccess: rip %#llx, address %#llx%s\n",
            tf->rip, read_cr2(), (tf->error & 1) ? " (a page that is there: SMAP)" : "");
    if (uaccess_probing) {
        uaccess_probing = 0;
        return 1;                       /* (a test asked for it: the process goes) */
    }
    if (uaccess_strict) {
        dump(tf);
        panic("user memory touched outside uaccess");
    }
    return (tf->error & 1) != 0;
}
void trap(struct trapframe *tf)
{
    if (tf->vector == 2 && smp_stopping)
        smp_stopped_here();             /* (smp_stop_others: power off, restart, panic) */
    if (tf->vector == 2 && smp_parking) {
        smp_park_here();                /* (S3: kept, halted, and back after the wake) */
        return;
    }
    if (tf->vector == 2 || tf->vector == 8 || tf->vector == 18) {
        dump(tf);                       /* (on an IST stack: no lock, no sleep) */
        panic(tf->vector == 2 ? "NMI" : tf->vector == 8 ? "double fault" : "machine check");
    }
    if (tf->vector >= 48 && tf->vector < 64) {
        smp_ipi((int)tf->vector);       /* (without the lock: its holder may be waiting) */
        return;
    }
    int user = (tf->cs & 3) != 0;
    if (user && current)
        acct_enter(current);            /* (waiting for the lock is the kernel's time) */
    uint64_t prof0 = kprof_on && tf->vector != 32 ? clock_ns() : 0;    /* (not the timer's) */
    int took = !bkl_mine();             /* from user mode, or an idle CPU woken */
    if (took) {
        bkl_lock();
        if (kprof_on)
            kprof_hold(user ? current : 0, KPROF_HOLD_TRAP + (int)tf->vector);
        ticks_catch_up();
    }
    if (user && current) {
        current->orig_nr = (uint64_t)-1;      /* not a syscall */
    }
    int pf = -1;                        /* a user address's page fault: uvm_fault's answer */
    if (tf->vector == 14 && current && read_cr2() < USER_TOP && !stray_user_access(tf) &&
        (tf->error & (PF_FETCH | PF_PRESENT)) != (PF_FETCH | PF_PRESENT))
        pf = uvm_fault(current, read_cr2(), (tf->error & PF_WRITE) != 0);
    if (tf->vector >= 32 && tf->vector < 48) {
        irq_handle((int)tf->vector - 32, user);
    } else if (tf->vector >= VEC_MSI0 && tf->vector < VEC_MSI0 + NMSI) {
        msi_handle((int)tf->vector - VEC_MSI0);
    } else if (pf == -ENOMEM && oom_fault(user)) {
        /* no memory for the page: a process killed to make room (ticket
           0110); the access is tried again, or this one dies of it */
    } else if (pf == 0) {
        /* (code from a page that is there but not executable: no fault
           mends that; it goes on to SIGSEGV below, not round again) */
        /* a user page the process may touch, now mapped (the kernel takes
           these too, when a syscall uses a user buffer) */
    } else if (!user && tf->vector == 14 && tf->rip >= (uint64_t)(unsigned long)uaccess_start &&
               tf->rip < (uint64_t)(unsigned long)uaccess_fault) {
        /* a copy to or from user memory (uaccess.S) that cannot be made:
           the copy returns -EFAULT, the process lives on (ticket 0024) */
        tf->rip = (uint64_t)(unsigned long)uaccess_fault;
    } else if (user && current && rulsw_trap(tf)) {
        /* an NT process's exception or int 0x2d: answered by NOT (rulsw.c) */
    } else if (current && (user || (tf->vector == 14 && read_cr2() < USER_TOP))) {
        int sig = fault_signal(tf->vector);
        if (tf->vector == 14 && pf == -EFAULT)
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
                kprintf("rainyday: pid %d (%s): %s at rip %#llx", current->pid, current->name,
                        sig == SIGSEGV ? "segmentation fault" : sig == SIGBUS && tf->vector == 14 ? "bus error (past a file's end)" : exception_names[tf->vector],
                        tf->rip);
                if (tf->vector == 14)
                    kprintf(", address %#llx", read_cr2());
                kprintf("\n");
            }
            dies = 1;
        }
        struct ksiginfo k = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        k.code = sig == SIGSEGV ? 1 : sig == SIGFPE ? 1 : sig == SIGILL ? 2 : SI_KERNEL;
        if (tf->vector == 1)
            k.code = 2;                 /* TRAP_TRACE: a single step */
        if (tf->vector == 14) {         /* SEGV_ACCERR for a page that is there; BUS_ADRERR */
            k.code = sig == SIGBUS ? 2 : (tf->error & 1) ? 2 : 1;
            k.addr = read_cr2();
        } else {
            k.addr = tf->rip;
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
        kprof_add(user ? current : 0, 100000 + (int)tf->vector, clock_ns() - prof0);
    if (user) {
        user_return(tf);                /* (it lets the lock go) */
    } else if (took) {
        smp_kick();
        kprof_hold(0, 0);
        bkl_unlock();
    }
}

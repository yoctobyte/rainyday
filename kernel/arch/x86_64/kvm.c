/* Rainyday x86-64: /dev/kvm on Intel VT-x (the unit CONFIG_KVM; ticket
   0166, step 2). Linux's KVM interface, ioctl for ioctl, so QEMU (and in
   time cloud-hypervisor and Firecracker) run unchanged.

   What is here (step 2): a VM of vCPUs whose memory is the VMM's own
   (memory slots of its address space), EPT built from it page by page
   as the guest touches it; KVM_RUN with the shared kvm_run page; exits to
   the VMM for port I/O, MMIO (a short decoder of the moves MMIO uses:
   kvm_emul.c), HLT, shutdown and the interrupt window; ioeventfds.
   Interrupt controllers stay in the VMM (QEMU's kernel_irqchip=off: no
   KVM_CREATE_IRQCHIP): the kernel injects what KVM_INTERRUPT and KVM_NMI
   give it. CPUID from the VMM's table, MSRs the guest may have kept
   here, XSAVE state and XCR0 switched around each entry.

   Security (umbrella 0051: core code, checked twice):
   - A guest reaches only memory its VMM gave it: EPT entries are made
     only from frames the VMM's own mappings hold (vfio's rule: the page
     faulted in for writing first, then pinned), and every frame mapped
     stays pinned until its entry goes (a slot changed or deleted, the VM
     gone). EPT entries are removed with every vCPU out of the guest (each
     running one is kicked and waited for) and an INVEPT on its next
     entry on each CPU.
   - A guest event loop that never exits (#AC, #DB: CVE-2015-5307,
     -8104) cannot hold a CPU: both are intercepted and reflected.
   - Host NMIs and interrupts exit the guest and are taken by the host.
   - MSRs: all exit; only those listed here are emulated, the rest #GP.
   - The MMIO decoder knows a few instructions and refuses the rest (an
     emulation failure to the VMM), never guesses.

   Not here yet: AMD-V, an in-kernel irqchip (irqfd, KVM_IRQ_LINE),
   dirty logging, VPID, large EPT pages, nested VMX for guests, kvmclock.

   Locking: ioctls run under the big lock. KVM_RUN lets it go only for
   the entry itself (interrupts off), as a return to user mode does. */
#include <stdint.h>
#include "../../kvm.h"
#include "../../fs.h"
#include "../../proc.h"
#include "../../mm.h"
#include "../../errno.h"
#include "../../kmalloc.h"
#include "../../kprintf.h"
#include "../../uaccess.h"
#include "../../lib/string.h"
#include "asm/smp.h"
#include "asm/fpu.h"
#include "x86.h"
#include "apic.h"
#include "kvm_x86.h"
#include "tsc.h"
#include "../../nospec.h"

uint64_t clock_ns(void);

#define O_RDWR 2

/* ---- VMX: MSRs, VMCS fields, controls (Intel SDM vol. 3, appendices A, B) ---- */

#define MSR_FEATURE_CONTROL 0x3A
#define MSR_VMX_BASIC       0x480
#define MSR_VMX_CR0_FIXED0  0x486
#define MSR_VMX_CR0_FIXED1  0x487
#define MSR_VMX_CR4_FIXED0  0x488
#define MSR_VMX_CR4_FIXED1  0x489
#define MSR_VMX_PROCBASED2  0x48B
#define MSR_VMX_EPT_VPID    0x48C
#define MSR_VMX_TRUE_PIN    0x48D
#define MSR_VMX_TRUE_PROC   0x48E
#define MSR_VMX_TRUE_EXIT   0x48F
#define MSR_VMX_TRUE_ENTRY  0x490
#define MSR_PAT             0x277
#define MCG_CTL_P           (1ull << 8)

enum {
    G_ES_SEL = 0x800, G_CS_SEL = 0x802, G_SS_SEL = 0x804, G_DS_SEL = 0x806, G_FS_SEL = 0x808, G_GS_SEL = 0x80A,
    G_LDTR_SEL = 0x80C, G_TR_SEL = 0x80E,
    H_ES_SEL = 0xC00, H_CS_SEL = 0xC02, H_SS_SEL = 0xC04, H_DS_SEL = 0xC06, H_FS_SEL = 0xC08, H_GS_SEL = 0xC0A,
    H_TR_SEL = 0xC0C,
    C_TSC_OFFSET = 0x2010, C_EPT_POINTER = 0x201A, R_GUEST_PHYS = 0x2400,
    G_LINK_POINTER = 0x2800, G_DEBUGCTL = 0x2802, G_PAT = 0x2804, G_EFER = 0x2806, G_PDPTE0 = 0x280A,
    H_PAT = 0x2C00, H_EFER = 0x2C02,
    C_PIN = 0x4000, C_PROC = 0x4002, C_EXC_BITMAP = 0x4004, C_PF_MASK = 0x4006, C_PF_MATCH = 0x4008,
    C_CR3_COUNT = 0x400A, C_EXIT = 0x400C, C_EXIT_STORE_COUNT = 0x400E, C_EXIT_LOAD_COUNT = 0x4010,
    C_ENTRY = 0x4012, C_ENTRY_LOAD_COUNT = 0x4014, C_ENTRY_INTR = 0x4016, C_ENTRY_ERR = 0x4018,
    C_ENTRY_LEN = 0x401A, C_TPR_THRESHOLD = 0x401C, C_PROC2 = 0x401E,
    R_INSN_ERROR = 0x4400, R_EXIT_REASON = 0x4402, R_EXIT_INTR = 0x4404, R_EXIT_INTR_ERR = 0x4406,
    R_IDT_INFO = 0x4408, R_IDT_ERR = 0x440A, R_EXIT_LEN = 0x440C, R_INSN_INFO = 0x440E,
    G_ES_LIMIT = 0x4800, G_LDTR_LIMIT = 0x480C, G_TR_LIMIT = 0x480E, G_GDTR_LIMIT = 0x4810, G_IDTR_LIMIT = 0x4812,
    G_ES_AR = 0x4814, G_LDTR_AR = 0x4820, G_TR_AR = 0x4822, G_INTERRUPTIBILITY = 0x4824, G_ACTIVITY = 0x4826,
    G_SYSENTER_CS = 0x482A, H_SYSENTER_CS = 0x4C00,
    C_CR0_MASK = 0x6000, C_CR4_MASK = 0x6002, C_CR0_SHADOW = 0x6004, C_CR4_SHADOW = 0x6006,
    R_QUAL = 0x6400, R_GUEST_LINEAR = 0x640A,
    G_CR0 = 0x6800, G_CR3 = 0x6802, G_CR4 = 0x6804, G_ES_BASE = 0x6806, G_LDTR_BASE = 0x6812, G_TR_BASE = 0x6814,
    G_GDTR_BASE = 0x6816, G_IDTR_BASE = 0x6818, G_DR7 = 0x681A, G_RSP = 0x681C, G_RIP = 0x681E,
    G_RFLAGS = 0x6820, G_PENDING_DBG = 0x6822, G_SYSENTER_ESP = 0x6824, G_SYSENTER_EIP = 0x6826,
    H_CR0 = 0x6C00, H_CR3 = 0x6C02, H_CR4 = 0x6C04, H_FS_BASE = 0x6C06, H_GS_BASE = 0x6C08, H_TR_BASE = 0x6C0A,
    H_GDTR_BASE = 0x6C0C, H_IDTR_BASE = 0x6C0E, H_SYSENTER_ESP = 0x6C10, H_SYSENTER_EIP = 0x6C12,
    H_RSP = 0x6C14, H_RIP = 0x6C16,
};
/* the segment fields: ES, CS, SS, DS, FS, GS, LDTR, TR in that order, 2 apart */
#define SEG_SEL(i)   (0x800 + 2 * (i))
#define SEG_LIMIT(i) (0x4800 + 2 * (i))
#define SEG_AR(i)    (0x4814 + 2 * (i))
#define SEG_BASE(i)  (0x6806 + 2 * (i))
enum { S_ES, S_CS, S_SS, S_DS, S_FS, S_GS, S_LDTR, S_TR };

/* pin-based */
#define PIN_EXTINT  (1u << 0)
#define PIN_NMI     (1u << 3)
#define PIN_VNMI    (1u << 5)
#define PIN_PREEMPT (1u << 6)
#define MSR_VMX_MISC 0x485
#define C_PREEMPT_TIMER 0x482E
#define X_PREEMPT_TIMER 52
/* processor-based */
#define PROC_INTR_WINDOW (1u << 2)
#define PROC_TSC_OFFSET  (1u << 3)
#define PROC_HLT         (1u << 7)
#define PROC_INVLPG      (1u << 9)
#define PROC_MWAIT       (1u << 10)
#define PROC_RDPMC       (1u << 11)
#define PROC_RDTSC       (1u << 12)
#define PROC_CR3_LOAD    (1u << 15)
#define PROC_CR3_STORE   (1u << 16)
#define PROC_CR8_LOAD    (1u << 19)
#define PROC_CR8_STORE   (1u << 20)
#define PROC_NMI_WINDOW  (1u << 22)
#define PROC_MOV_DR      (1u << 23)
#define PROC_UNCOND_IO   (1u << 24)
#define PROC_IO_BITMAPS  (1u << 25)
#define PROC_MSR_BITMAPS (1u << 28)
#define PROC_MONITOR     (1u << 29)
#define PROC_SECONDARY   (1u << 31)
/* secondary */
#define PROC2_EPT        (1u << 1)
#define PROC2_RDTSCP     (1u << 3)
#define PROC2_VPID       (1u << 5)
#define PROC2_WBINVD     (1u << 6)
#define PROC2_UNRESTRICTED (1u << 7)
#define PROC2_INVPCID    (1u << 12)
#define PROC2_XSAVES     (1u << 20)
/* exit */
#define EXIT_HOST_64     (1u << 9)
#define EXIT_ACK_INTR    (1u << 15)
#define EXIT_SAVE_PAT    (1u << 18)
#define EXIT_LOAD_PAT    (1u << 19)
#define EXIT_SAVE_EFER   (1u << 20)
#define EXIT_LOAD_EFER   (1u << 21)
/* entry */
#define ENTRY_IA32E      (1u << 9)
#define ENTRY_LOAD_PAT   (1u << 14)
#define ENTRY_LOAD_EFER  (1u << 15)

/* basic exit reasons */
enum {
    X_EXCEPTION = 0, X_EXTINT = 1, X_TRIPLE = 2, X_INIT = 3, X_SIPI = 4, X_INTR_WINDOW = 7, X_NMI_WINDOW = 8,
    X_TASK_SWITCH = 9, X_CPUID = 10, X_GETSEC = 11, X_HLT = 12, X_INVD = 13, X_INVLPG = 14, X_RDPMC = 15,
    X_RDTSC = 16, X_RSM = 17, X_VMCALL = 18, X_VMCLEAR = 19, X_VMLAUNCH = 20, X_VMPTRLD = 21, X_VMPTRST = 22,
    X_VMREAD = 23, X_VMRESUME = 24, X_VMWRITE = 25, X_VMXOFF = 26, X_VMXON = 27, X_CR = 28, X_DR = 29,
    X_IO = 30, X_RDMSR = 31, X_WRMSR = 32, X_BAD_GUEST = 33, X_BAD_MSR_LOAD = 34, X_MWAIT = 36,
    X_MTF = 37, X_MONITOR = 39, X_PAUSE = 40, X_MCE_ENTRY = 41, X_TPR = 43, X_APIC_ACCESS = 44,
    X_GDTR_IDTR = 46, X_LDTR_TR = 47, X_EPT_VIOLATION = 48, X_EPT_MISCONFIG = 49, X_INVEPT = 50,
    X_RDTSCP = 51, X_PREEMPT = 52, X_INVVPID = 53, X_WBINVD = 54, X_XSETBV = 55, X_RDRAND = 57,
    X_INVPCID = 58, X_VMFUNC = 59, X_ENCLS = 60, X_RDSEED = 61, X_XSAVES = 63, X_XRSTORS = 64,
    X_UMWAIT = 67, X_TPAUSE = 68,
};

/* event injection: valid, type (interrupt 0, NMI 2, hardware exception 3, software interrupt 4, software exception 6), error code */
#define INTR_VALID   (1u << 31)
#define INTR_ERRCODE (1u << 11)
#define INTR_T_EXT   (0u << 8)
#define INTR_T_NMI   (2u << 8)
#define INTR_T_HWEXC (3u << 8)
#define INTR_T_SWINT (4u << 8)
#define INTR_T_SWEXC (6u << 8)

#define CR0_PE (1ul << 0)
#define CR0_MP (1ul << 1)
#define CR0_EM (1ul << 2)
#define CR0_TS (1ul << 3)
#define CR0_ET (1ul << 4)
#define CR0_NE (1ul << 5)
#define CR0_WP (1ul << 16)
#define CR0_AM (1ul << 18)
#define CR0_NW (1ul << 29)
#define CR0_CD (1ul << 30)
#define CR0_PG (1ul << 31)
#define CR4_PSE (1ul << 4)
#define CR4_PAE (1ul << 5)
#define CR4_PGE (1ul << 7)
#define CR4_VMXE (1ul << 13)
#define CR4_SMXE (1ul << 14)
#define CR4_OSXSAVE (1ul << 18)
#define CR4_PCIDE (1ul << 17)
#define CR4_LA57 (1ul << 12)
#define CR4_PKE (1ul << 22)
#define EFER_SCE (1ul << 0)
#define EFER_LME (1ul << 8)
#define EFER_LMA (1ul << 10)
#define EFER_NXE (1ul << 11)

/* ---- the VMX instructions (as bytes: see vmx_entry.S); 0: done ---- */

static inline int vmx_ok_flags(uint8_t bad) { return bad ? -1 : 0; }

static int vmxon(uint64_t pa)
{
    uint8_t bad;
    __asm__ volatile (".byte 0xf3, 0x0f, 0xc7, 0x30\n\tsetbe %0" : "=q"(bad) : "a"(&pa) : "cc", "memory");
    return vmx_ok_flags(bad);
}

static int vmclear(uint64_t pa)
{
    uint8_t bad;
    __asm__ volatile (".byte 0x66, 0x0f, 0xc7, 0x30\n\tsetbe %0" : "=q"(bad) : "a"(&pa) : "cc", "memory");
    return vmx_ok_flags(bad);
}

static int vmptrld(uint64_t pa)
{
    uint8_t bad;
    __asm__ volatile (".byte 0x0f, 0xc7, 0x30\n\tsetbe %0" : "=q"(bad) : "a"(&pa) : "cc", "memory");
    return vmx_ok_flags(bad);
}

static uint64_t vmread(uint64_t field)
{
    uint64_t v;
    __asm__ volatile (".byte 0x0f, 0x78, 0xd0" : "=a"(v) : "d"(field) : "cc");
    return v;
}

static void vmwrite(uint64_t field, uint64_t v)
{
    __asm__ volatile (".byte 0x0f, 0x79, 0xd0" : : "d"(field), "a"(v) : "cc");
}

/* INVEPT type 1 (this EPTP's mappings) or 2 (all) */
static void invept(int type, uint64_t eptp)
{
    uint64_t desc[2] = { eptp, 0 };
    __asm__ volatile (".byte 0x66, 0x0f, 0x38, 0x80, 0x08" : : "a"(desc), "c"((uint64_t)type) : "cc", "memory");
}

int vmx_run(struct vmx_gprs *g, int launched);
extern char vmx_exit_point[];

/* ---- what this CPU can do ---- */

static struct {
    int probed, ok;
    uint32_t revision;
    uint32_t pin, proc, proc2, exit, entry;     /* the controls, adjusted */
    uint64_t cr0_fixed0, cr0_fixed1, cr4_fixed0, cr4_fixed1;
    uint64_t ept_cap;
    int invept_single;
    int preempt;                        /* the VMX-preemption timer: there (a guest's APIC timer while it runs) */
    int preempt_shift;                  /* it counts the TSC >> this */
    const char *why;
} vmx;

/* want's bits, as the capability MSR allows: must-be-one ones added; 0 if a wanted bit is not allowed */
static int adjust(uint32_t msr, uint32_t want, uint32_t *out)
{
    uint64_t v = rdmsr(msr);
    uint32_t must = (uint32_t)v, may = (uint32_t)(v >> 32);
    *out = (want | must) & may;
    return (want & ~may) == 0;
}

static void vmx_probe(void)
{
    if (vmx.probed)
        return;
    vmx.probed = 1;
    uint32_t r[4];
    cpuid(0, 0, r);
    if (r[1] != 0x756e6547 || r[2] != 0x6c65746e || r[3] != 0x49656e69) {     /* "GenuineIntel" */
        vmx.why = "not an Intel CPU (AMD-V: not yet)";
        return;
    }
    cpuid(1, 0, r);
    if (!(r[2] & (1u << 5))) {
        vmx.why = "no VMX";
        return;
    }
    uint64_t fc = rdmsr(MSR_FEATURE_CONTROL);
    if ((fc & 1) && !(fc & 4)) {
        vmx.why = "VMX off in the firmware (IA32_FEATURE_CONTROL locked)";
        return;
    }
    uint64_t basic = rdmsr(MSR_VMX_BASIC);
    if (!(basic & (1ull << 55))) {
        vmx.why = "no TRUE controls";
        return;
    }
    if (((basic >> 50) & 15) != 6) {
        vmx.why = "VMCS not write-back";
        return;
    }
    vmx.revision = (uint32_t)basic & 0x7FFFFFFF;
    vmx.cr0_fixed0 = rdmsr(MSR_VMX_CR0_FIXED0);
    vmx.cr0_fixed1 = rdmsr(MSR_VMX_CR0_FIXED1);
    vmx.cr4_fixed0 = rdmsr(MSR_VMX_CR4_FIXED0);
    vmx.cr4_fixed1 = rdmsr(MSR_VMX_CR4_FIXED1);
    int ok = adjust(MSR_VMX_TRUE_PIN, PIN_EXTINT | PIN_NMI | PIN_VNMI, &vmx.pin);
    ok = ok && adjust(MSR_VMX_TRUE_PROC, PROC_TSC_OFFSET | PROC_HLT | PROC_MWAIT | PROC_RDPMC | PROC_MOV_DR |
                                         PROC_UNCOND_IO | PROC_MONITOR | PROC_SECONDARY |
                                         PROC_CR8_LOAD | PROC_CR8_STORE, &vmx.proc);   /* (CR8: else the guest sets the host's TPR) */
    if (!ok) {
        vmx.why = "the primary controls";
        return;
    }
    if (vmx.proc & (PROC_CR3_LOAD | PROC_CR3_STORE | PROC_INVLPG | PROC_RDTSC)) {
        vmx.why = "CR3 or RDTSC exiting forced";
        return;
    }
    if (!adjust(MSR_VMX_PROCBASED2, PROC2_EPT | PROC2_UNRESTRICTED | PROC2_WBINVD, &vmx.proc2)) {
        vmx.why = "no EPT or no unrestricted guest";
        return;
    }
    uint32_t p2;
    if (adjust(MSR_VMX_PROCBASED2, vmx.proc2 | PROC2_RDTSCP, &p2))
        vmx.proc2 = p2;
    if (adjust(MSR_VMX_PROCBASED2, vmx.proc2 | PROC2_INVPCID, &p2))
        vmx.proc2 = p2;
    if (!adjust(MSR_VMX_TRUE_EXIT, EXIT_HOST_64 | EXIT_SAVE_PAT | EXIT_LOAD_PAT | EXIT_SAVE_EFER | EXIT_LOAD_EFER,
                &vmx.exit) || (vmx.exit & EXIT_ACK_INTR)) {
        vmx.why = "the exit controls";
        return;
    }
    if (!adjust(MSR_VMX_TRUE_ENTRY, ENTRY_LOAD_PAT | ENTRY_LOAD_EFER, &vmx.entry)) {
        vmx.why = "the entry controls";
        return;
    }
    vmx.entry &= ~ENTRY_IA32E;          /* (set per entry, from the guest's EFER.LMA) */
    vmx.ept_cap = rdmsr(MSR_VMX_EPT_VPID);
    if (!(vmx.ept_cap & (1ull << 6)) || !(vmx.ept_cap & (1ull << 14)) || !(vmx.ept_cap & (1ull << 20))) {
        vmx.why = "EPT without 4 levels, write-back or INVEPT";
        return;
    }
    if (!(vmx.ept_cap & (1ull << 26)) && !(vmx.ept_cap & (1ull << 25))) {
        vmx.why = "no INVEPT type";
        return;
    }
    vmx.invept_single = (vmx.ept_cap & (1ull << 25)) != 0;
    uint32_t pin2;
    if (adjust(MSR_VMX_TRUE_PIN, vmx.pin | PIN_PREEMPT, &pin2)) {
        vmx.preempt = 1;
        vmx.preempt_shift = (int)(rdmsr(MSR_VMX_MISC) & 31);
    }
    vmx.ok = 1;
}

/* this CPU in VMX root operation (once, the first time a guest runs here) */
static uint64_t vmxon_page[MAXCPU];
static int vmxon_done[MAXCPU];

static int vmx_cpu_on(void)
{
    int c = cpu_index();
    if (vmxon_done[c])
        return 0;
    uint64_t fc = rdmsr(MSR_FEATURE_CONTROL);
    if (!(fc & 1))
        wrmsr(MSR_FEATURE_CONTROL, fc | 1 | 4);     /* (unlocked by the firmware: on outside SMX, locked) */
    else if (!(fc & 4))
        return -EOPNOTSUPP;
    if (!vmxon_page[c] && !(vmxon_page[c] = frame_alloc()))
        return -ENOMEM;
    *(uint32_t *)P2V(vmxon_page[c]) = vmx.revision;
    uint64_t cr0 = read_cr0(), cr4 = read_cr4();
    if (!(cr0 & CR0_NE) && (vmx.cr0_fixed0 & CR0_NE))
        write_cr0(cr0 |= CR0_NE);       /* (x87 errors as #MF, not the old IRQ 13: VMX wants it; Linux sets it too) */
    if ((~cr0 & vmx.cr0_fixed0) || (cr0 & ~vmx.cr0_fixed1)) {
        kprintf("kvm: cpu %d: CR0 %#llx not as VMX wants\n", c, (unsigned long long)cr0);
        return -EOPNOTSUPP;
    }
    write_cr4(cr4 | CR4_VMXE);
    if (vmxon(vmxon_page[c]) < 0) {
        write_cr4(cr4);
        kprintf("kvm: cpu %d: VMXON failed\n", c);
        return -EIO;
    }
    vmxon_done[c] = 1;
    return 0;
}

/* S3 and hibernation: VMX root operation is gone after a sleep; done again as needed */
void kvm_cpu_lost(void)
{
    for (int c = 0; c < MAXCPU; c++)
        vmxon_done[c] = 0;
}

/* ---- EPT: the guest's physical memory, 4 KiB pages of the VMM's ---- */

#define EPT_R 1ull
#define EPT_W 2ull
#define EPT_X 4ull
#define EPT_WB (6ull << 3)
#define EPT_ADDR 0x000FFFFFFFFFF000ull
#define GPA_LIMIT (1ull << 48)          /* (4 levels) */

/* the leaf for gpa: its address (making the tables on the way if make), or 0 */
static uint64_t *ept_leaf(struct kvm_vm *vm, uint64_t gpa, int make)
{
    uint64_t *t = P2V(vm->ept_root);
    for (int level = 3; level > 0; level--) {
        uint64_t *e = &t[(gpa >> (12 + 9 * level)) & 511];
        if (!(*e & EPT_R)) {
            if (!make)
                return 0;
            uint64_t f = frame_alloc();
            if (!f)
                return 0;
            *e = f | EPT_R | EPT_W | EPT_X;
        }
        t = P2V(*e & EPT_ADDR);
    }
    return &t[(gpa >> 12) & 511];
}

/* every vCPU of vm out of the guest, and each to INVEPT at its next entry:
   EPT entries removed from here on cannot be used */
static void ept_flush(struct kvm_vm *vm)
{
    vm->ept_gen++;
    for (int i = 0; i < vm->nvcpu; i++) {
        struct kvm_vcpu *v = vm->vcpu[i];
        if (!v || !v->in_guest)
            continue;
        if (v->cpu >= 0 && v->cpu != cpu_index())
            apic_send_ipi(cpus[v->cpu].apic_id, VEC_RESCHED);   /* (any interrupt: a VM exit) */
        while (v->in_guest)
            cpu_relax();
    }
}

/* the walk below table t at level (3: the root), its leaves in [lo, hi) unpinned and cleared; tables freed if all (free_tables) */
static void ept_clear(struct kvm_vm *vm, uint64_t *t, int level, uint64_t base, uint64_t lo, uint64_t hi, int free_tables)
{
    uint64_t span = 1ull << (12 + 9 * level);
    for (int i = 0; i < 512; i++) {
        uint64_t a = base + (uint64_t)i * span;
        if (a >= hi || a + span <= lo || !(t[i] & EPT_R))
            continue;
        if (level == 0) {
            frame_unpin(t[i] & EPT_ADDR);
            vm->mapped--;
            t[i] = 0;
            continue;
        }
        uint64_t *sub = P2V(t[i] & EPT_ADDR);
        ept_clear(vm, sub, level - 1, a, lo, hi, free_tables);
        if (free_tables) {
            frame_free(t[i] & EPT_ADDR);
            t[i] = 0;
        }
    }
}

/* [gpa, gpa + size) out of the guest: every vCPU out first, then the frames let go */
static void ept_unmap(struct kvm_vm *vm, uint64_t gpa, uint64_t size)
{
    ept_flush(vm);
    ept_clear(vm, P2V(vm->ept_root), 3, 0, gpa, gpa + size, 0);
}

static struct kvm_slot *slot_of(struct kvm_vm *vm, uint64_t gpa)
{
    for (int i = 0; i < KVM_SLOTS; i++) {
        struct kvm_slot *s = &vm->slot[i];
        if (s->used && gpa >= s->gpa && gpa - s->gpa < s->size)
            return s;
    }
    return 0;
}

/* gpa's page made present in EPT from its slot's memory (write: the guest
   wrote). 0: mapped (try the access again); 1: MMIO (no slot, or a write to
   a read-only one); <0: the VMM's memory is not there (-EFAULT) */
static int ept_map_one(struct kvm_vcpu *v, uint64_t gpa, int write)
{
    struct kvm_vm *vm = v->vm;
    struct kvm_slot *s = slot_of(vm, gpa);
    if (!s || (write && (s->flags & KVM_MEM_READONLY)))
        return 1;
    uint64_t hva = s->hva + (PAGE_ROUND_DOWN(gpa) - s->gpa);
    struct vma *a = uvm_find(current, hva);
    if (!a || !(a->prot & PROT_READ) || (a->flags & VMA_IO))
        return -EFAULT;
    /* writable for the guest only where the VMM may write, and then the
       VMM's own page (a write fault: never a page shared copy-on-write,
       a file's cached page it may only read, or the zero page) */
    int w = (a->prot & PROT_WRITE) && !(a->flags & VMA_NOWRITE) && !(s->flags & KVM_MEM_READONLY);
    if (write && !w)
        return -EFAULT;                 /* (a slot over memory the VMM may only read: as Linux's) */
    if (uvm_fault_wait(current, hva, w) != 0)        /* (may sleep: the slot looked up again below) */
        return -EFAULT;
    s = slot_of(vm, gpa);
    if (!s || s->hva + (PAGE_ROUND_DOWN(gpa) - s->gpa) != hva || current->mm != vm->mm)
        return 0;                       /* (changed meanwhile: the access again) */
    uint64_t pa = PAGE_ROUND_DOWN(uvm_lookup(current, hva));
    if (!pa || !frame_is_ram(pa))
        return -EFAULT;
    uint64_t *e = ept_leaf(vm, gpa, 1);
    if (!e)
        return -ENOMEM;
    if (*e & EPT_R) {                   /* (another vCPU mapped it meanwhile) */
        if ((*e & EPT_ADDR) == pa && (!write || (*e & EPT_W)))
            return 0;
        ept_flush(vm);                  /* (a different frame now: the old one let go) */
        frame_unpin(*e & EPT_ADDR);
        vm->mapped--;
        *e = 0;
    }
    frame_pin(pa);                      /* (let go when the entry goes) */
    vm->mapped++;
    *e = pa | EPT_R | EPT_X | (w ? EPT_W : 0) | EPT_WB;
    return 0;
}

/* an EPT violation on guest RAM: that page, and the rest of its aligned
   block of EPT_AROUND pages in the same slot (a guest touches its memory
   in order: one exit per block instead of per page, which counts most
   nested). The others are best-effort: one not RAM, or that the VMM may
   not map, is left for its own fault. 1: not RAM (MMIO), <0: refused. */
#define EPT_AROUND 16
static int ept_fault(struct kvm_vcpu *v, uint64_t gpa, int write)
{
    int r = ept_map_one(v, gpa, write);
    if (r != 0)
        return r;
    uint64_t base = gpa & ~((uint64_t)EPT_AROUND * PAGE_SIZE - 1);
    for (int i = 0; i < EPT_AROUND; i++) {
        uint64_t g = base + (uint64_t)i * PAGE_SIZE;
        if (g == PAGE_ROUND_DOWN(gpa))
            continue;
        struct kvm_slot *sl = slot_of(v->vm, g);
        if (!sl || sl != slot_of(v->vm, gpa))
            continue;
        uint64_t *e = ept_leaf(v->vm, g, 0);
        if (e && (*e & EPT_R))
            continue;
        ept_map_one(v, g, 0);
    }
    return 0;
}

/* ---- the guest's memory through its VMM's (for the emulation) ---- */

static int gpa_copy(struct kvm_vcpu *v, uint64_t gpa, void *buf, uint64_t n, int write)
{
    while (n) {
        struct kvm_slot *s = slot_of(v->vm, gpa);
        if (!s || (write && (s->flags & KVM_MEM_READONLY)))
            return -1;
        uint64_t take = s->size - (gpa - s->gpa);
        if (take > n)
            take = n;
        uint64_t hva = s->hva + (gpa - s->gpa);
        long r = write ? copy_to_user(hva, buf, take) : copy_from_user(buf, hva, take);
        if (r)
            return -1;
        gpa += take;
        buf = (uint8_t *)buf + take;
        n -= take;
    }
    return 0;
}

int kvm_read_gpa(struct kvm_vcpu *v, uint64_t gpa, void *buf, uint64_t n)
{
    return gpa_copy(v, gpa, buf, n, 0);
}

int kvm_write_gpa(struct kvm_vcpu *v, uint64_t gpa, const void *buf, uint64_t n)
{
    return gpa_copy(v, gpa, (void *)buf, n, 1);
}

/* ---- memory slots ---- */

static long set_memory(struct kvm_vm *vm, uint64_t arg)
{
    struct kvm_userspace_memory_region m;
    if (copy_from_user(&m, arg, sizeof m))
        return -EFAULT;
    if ((m.slot & 0xFFFF0000u) || m.slot >= KVM_SLOTS)
        return -EINVAL;                 /* (address space 0 only: no SMM's) */
    if (m.flags & ~(uint32_t)(KVM_MEM_LOG_DIRTY_PAGES | KVM_MEM_READONLY))
        return -EINVAL;
    /* (KVM_MEM_LOG_DIRTY_PAGES taken: KVM_GET_DIRTY_LOG says every page dirty, which
       is never wrong, only slow: a VGA's redraws, a migration's copies) */
    if ((m.guest_phys_addr | m.memory_size | m.userspace_addr) & (PAGE_SIZE - 1))
        return -EINVAL;
    struct kvm_slot *s = &vm->slot[array_index_nospec(m.slot, KVM_SLOTS)];      /* (0163) */
    if (m.memory_size == 0) {           /* deleted */
        if (s->used)
            ept_unmap(vm, s->gpa, s->size);
        memset(s, 0, sizeof *s);
        return 0;
    }
    if (m.guest_phys_addr + m.memory_size < m.guest_phys_addr || m.guest_phys_addr + m.memory_size > GPA_LIMIT ||
        m.userspace_addr + m.memory_size < m.userspace_addr || m.userspace_addr + m.memory_size > USER_TOP)
        return -EINVAL;
    for (int i = 0; i < KVM_SLOTS; i++) {
        struct kvm_slot *o = &vm->slot[i];
        if (i != (int)m.slot && o->used && m.guest_phys_addr < o->gpa + o->size &&
            o->gpa < m.guest_phys_addr + m.memory_size)
            return -EEXIST;             /* (overlapping another: Linux's answer) */
    }
    if (s->used && s->gpa == m.guest_phys_addr && s->size == m.memory_size && s->hva == m.userspace_addr) {
        if (s->flags != m.flags)        /* (only its flags: read-only now or not) */
            ept_unmap(vm, s->gpa, s->size);
        s->flags = m.flags;
        return 0;
    }
    if (s->used)
        ept_unmap(vm, s->gpa, s->size); /* (moved or resized: as deleted and made) */
    s->used = 1;
    s->flags = m.flags;
    s->gpa = m.guest_phys_addr;
    s->size = m.memory_size;
    s->hva = m.userspace_addr;
    return 0;
}

/* ---- a vCPU's state in its VMCS ---- */

#define MSR_STAR_    0xC0000081
#define MSR_LSTAR_   0xC0000082
#define MSR_CSTAR_   0xC0000083
#define MSR_FMASK_   0xC0000084
#define MSR_KGSBASE  0xC0000102
#define MSR_TSC_AUX  0xC0000103

extern const uint64_t cpu_gdt_size;    /* cpu.c: one CPU's GDT, bytes */

struct __attribute__((packed)) dtr {
    uint16_t limit;
    uint64_t base;
};

static void sgdt(struct dtr *d)
{
    __asm__ volatile (".byte 0x0f, 0x01, 0x00" : : "a"(d) : "memory");      /* sgdt (%rax) */
}

static void sidt(struct dtr *d)
{
    __asm__ volatile (".byte 0x0f, 0x01, 0x08" : : "a"(d) : "memory");      /* sidt (%rax) */
}

static uint64_t rdtsc_(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/* a kvm_segment as the VMCS keeps it: access rights (unusable: bit 16) */
static uint32_t seg_ar(const struct kvm_segment *s)
{
    if (s->unusable || !s->present)
        return 1u << 16;
    return (s->type & 15u) | (s->s & 1u) << 4 | (s->dpl & 3u) << 5 | 1u << 7 | (s->avl & 1u) << 12 |
           (s->l & 1u) << 13 | (s->db & 1u) << 14 | (s->g & 1u) << 15;
}

static void put_seg(int i, const struct kvm_segment *s)
{
    vmwrite(SEG_SEL(i), s->selector);
    vmwrite(SEG_LIMIT(i), s->limit);
    vmwrite(SEG_AR(i), seg_ar(s));
    vmwrite(SEG_BASE(i), s->base);
}

static void get_seg(int i, struct kvm_segment *s)
{
    uint32_t ar = (uint32_t)vmread(SEG_AR(i));
    memset(s, 0, sizeof *s);
    s->selector = (uint16_t)vmread(SEG_SEL(i));
    s->limit = (uint32_t)vmread(SEG_LIMIT(i));
    s->base = vmread(SEG_BASE(i));
    s->unusable = (ar >> 16) & 1;
    s->type = ar & 15;
    s->s = (ar >> 4) & 1;
    s->dpl = (ar >> 5) & 3;
    s->present = !s->unusable && ((ar >> 7) & 1);
    s->avl = (ar >> 12) & 1;
    s->l = (ar >> 13) & 1;
    s->db = (ar >> 14) & 1;
    s->g = (ar >> 15) & 1;
}

/* the CR0 and CR4 the guest runs with, for those it sees (VMX's fixed bits
   in; unrestricted guest: PE and PG as the guest has them) */
static uint64_t real_cr0(uint64_t cr0)
{
    return (cr0 | (vmx.cr0_fixed0 & ~(CR0_PE | CR0_PG))) & vmx.cr0_fixed1;
}

static uint64_t real_cr4(uint64_t cr4)
{
    return (cr4 | vmx.cr4_fixed0) & vmx.cr4_fixed1;
}

static int pae_paging(const struct kvm_sregs *s)
{
    return (s->cr0 & CR0_PG) && (s->cr4 & CR4_PAE) && !(s->efer & EFER_LMA);
}

/* PAE paging's four PDPTEs, from guest memory at CR3 (as MOV to CR3 would
   load them; not loaded: it may sleep). -1: reserved bits (a #GP) */
static int load_pdptes(struct kvm_vcpu *v)
{
    uint64_t pdpte[4];
    if (kvm_read_gpa(v, v->sregs.cr3 & ~31ull, pdpte, sizeof pdpte) < 0)
        return -1;
    for (int i = 0; i < 4; i++)
        if ((pdpte[i] & 1) && (pdpte[i] & 0x1E6))
            return -1;
    memcpy(v->pdpte, pdpte, sizeof pdpte);
    return 0;
}

static uint32_t entry_controls(const struct kvm_vcpu *v)
{
    return vmx.entry | ((v->sregs.efer & EFER_LMA) ? ENTRY_IA32E : 0);
}

/* the VMCS made current here, the host's state of this CPU in it, the guest's from v */
static void vmcs_load(struct kvm_vcpu *v)
{
    int c = cpu_index();
    static uint64_t last_vmcs[MAXCPU];
    if (last_vmcs[c] != v->vmcs) {      /* (0163: another vCPU here, maybe another VM's: Linux's IBPB) */
        cpu_ibpb();
        last_vmcs[c] = v->vmcs;
    }
    vmptrld(v->vmcs);
    v->cpu = c;
    if (v->fresh) {
        v->fresh = 0;
        vmwrite(G_LINK_POINTER, ~0ull);
        vmwrite(C_PIN, vmx.pin);
        vmwrite(C_PROC, vmx.proc);
        vmwrite(C_PROC2, vmx.proc2);
        vmwrite(C_EXIT, vmx.exit);
            vmwrite(C_EXC_BITMAP, (1u << 1) | (1u << 17));     /* #DB, #AC (endless loops: CVE-2015-8104, -5307) */
        vmwrite(C_PF_MASK, 0);
        vmwrite(C_PF_MATCH, 0);
        vmwrite(C_CR3_COUNT, 0);
        vmwrite(C_EXIT_STORE_COUNT, 0);
        vmwrite(C_EXIT_LOAD_COUNT, 0);
        vmwrite(C_ENTRY_LOAD_COUNT, 0);
        vmwrite(C_TPR_THRESHOLD, 0);
        vmwrite(C_CR0_MASK, ~CR0_TS);   /* (every CR0 bit but TS the guest changes through us; CR4 all) */
        vmwrite(C_CR4_MASK, ~0ull);
        vmwrite(C_EPT_POINTER, v->vm->eptp);
        vmwrite(H_RIP, (uint64_t)(unsigned long)vmx_exit_point);
        vmwrite(H_CS_SEL, KERNEL_CS);
        vmwrite(H_SS_SEL, KERNEL_DS);
        vmwrite(H_DS_SEL, 0);
        vmwrite(H_ES_SEL, 0);
        vmwrite(H_FS_SEL, 0);
        vmwrite(H_GS_SEL, 0);
        vmwrite(H_SYSENTER_CS, 0);
        vmwrite(H_SYSENTER_ESP, 0);
        vmwrite(H_SYSENTER_EIP, 0);
        vmwrite(G_DEBUGCTL, 0);
        vmwrite(G_PENDING_DBG, 0);
        vmwrite(G_ACTIVITY, 0);
    }
    /* the host: this CPU's */
    struct dtr gd, id;
    sgdt(&gd);
    sidt(&id);
    uint16_t tr;
    __asm__ volatile (".byte 0x0f, 0x00, 0xc8" : "=a"(tr));    /* str %ax */
    const uint64_t *gdt = (const uint64_t *)(unsigned long)gd.base;
    uint64_t lo = gdt[tr >> 3], hi = gdt[(tr >> 3) + 1];
    vmwrite(H_TR_SEL, tr);
    vmwrite(H_TR_BASE, ((lo >> 16) & 0xFFFFFF) | ((lo >> 56) & 0xFF) << 24 | hi << 32);
    vmwrite(H_GDTR_BASE, gd.base);
    vmwrite(H_IDTR_BASE, id.base);
    vmwrite(H_CR0, read_cr0());
    vmwrite(H_CR3, read_cr3());
    vmwrite(H_CR4, read_cr4());
    vmwrite(H_FS_BASE, rdmsr(MSR_FS_BASE));     /* (the VMM's own, as it runs) */
    vmwrite(H_GS_BASE, rdmsr(MSR_GS_BASE));
    vmwrite(H_EFER, rdmsr(MSR_EFER));
    vmwrite(H_PAT, rdmsr(MSR_PAT));
    /* the guest */
    const struct kvm_sregs *s = &v->sregs;
    put_seg(S_CS, &s->cs);
    put_seg(S_DS, &s->ds);
    put_seg(S_ES, &s->es);
    put_seg(S_FS, &s->fs);
    put_seg(S_GS, &s->gs);
    put_seg(S_SS, &s->ss);
    put_seg(S_TR, &s->tr);
    put_seg(S_LDTR, &s->ldt);
    vmwrite(G_GDTR_BASE, s->gdt.base);
    vmwrite(G_GDTR_LIMIT, s->gdt.limit);
    vmwrite(G_IDTR_BASE, s->idt.base);
    vmwrite(G_IDTR_LIMIT, s->idt.limit);
    vmwrite(G_CR0, real_cr0(s->cr0));
    vmwrite(C_CR0_SHADOW, s->cr0);
    vmwrite(G_CR3, s->cr3);
    vmwrite(G_CR4, real_cr4(s->cr4));
    vmwrite(C_CR4_SHADOW, s->cr4);
    vmwrite(G_EFER, s->efer);
    vmwrite(C_ENTRY, entry_controls(v));
    if (pae_paging(s))
        for (int i = 0; i < 4; i++)
            vmwrite(G_PDPTE0 + 2 * i, v->pdpte[i]);
    vmwrite(G_RSP, v->rsp);
    vmwrite(G_RIP, v->rip);
    vmwrite(G_RFLAGS, v->rflags | 2);
    vmwrite(G_PAT, v->pat);
    vmwrite(G_SYSENTER_CS, v->sysenter_cs);
    vmwrite(G_SYSENTER_ESP, v->sysenter_esp);
    vmwrite(G_SYSENTER_EIP, v->sysenter_eip);
    vmwrite(G_DR7, 0x400);              /* (the guest's DR7 is kept, never live: no hardware breakpoints in guests) */
    vmwrite(G_INTERRUPTIBILITY, v->intr_state);
    vmwrite(C_TSC_OFFSET, v->tsc_offset);
    vmwrite(C_ENTRY_INTR, 0);
    v->launched = 0;
}

/* the guest's state back into v, the VMCS cleared (not current anywhere) */
static void vmcs_store(struct kvm_vcpu *v)
{
    struct kvm_sregs *s = &v->sregs;
    get_seg(S_CS, &s->cs);
    get_seg(S_DS, &s->ds);
    get_seg(S_ES, &s->es);
    get_seg(S_FS, &s->fs);
    get_seg(S_GS, &s->gs);
    get_seg(S_SS, &s->ss);
    get_seg(S_TR, &s->tr);
    get_seg(S_LDTR, &s->ldt);
    s->gdt.base = vmread(G_GDTR_BASE);
    s->gdt.limit = (uint16_t)vmread(G_GDTR_LIMIT);
    s->idt.base = vmread(G_IDTR_BASE);
    s->idt.limit = (uint16_t)vmread(G_IDTR_LIMIT);
    s->cr3 = vmread(G_CR3);
    s->cr0 = (s->cr0 & ~CR0_TS) | (vmread(G_CR0) & CR0_TS);    /* (TS is the guest's own) */
    s->efer = vmread(G_EFER);
    s->cr2 = v->g.cr2;
    v->rsp = vmread(G_RSP);
    v->rip = vmread(G_RIP);
    v->rflags = vmread(G_RFLAGS);
    v->pat = vmread(G_PAT);
    v->sysenter_cs = vmread(G_SYSENTER_CS);
    v->sysenter_esp = vmread(G_SYSENTER_ESP);
    v->sysenter_eip = vmread(G_SYSENTER_EIP);
    v->intr_state = (uint32_t)vmread(G_INTERRUPTIBILITY);
    vmclear(v->vmcs);
    v->cpu = -1;
    v->launched = 0;
}

/* into the guest's context on this CPU: its VMCS, FPU and MSRs (until
   vcpu_leave: nothing between may sleep) */
static void vcpu_enter(struct kvm_vcpu *v)
{
    if (v->loaded)
        return;
    vmcs_load(v);
    __asm__ volatile (".byte 0x8c, 0xd8" : "=a"(v->h_ds));     /* mov %ds, %ax */
    __asm__ volatile (".byte 0x8c, 0xc0" : "=a"(v->h_es));     /* mov %es, %ax */
    v->h_star = rdmsr(MSR_STAR_);
    v->h_lstar = rdmsr(MSR_LSTAR_);
    v->h_cstar = rdmsr(MSR_CSTAR_);
    v->h_fmask = rdmsr(MSR_FMASK_);
    v->h_kgsbase = rdmsr(MSR_KGSBASE);
    wrmsr(MSR_STAR_, v->star);
    wrmsr(MSR_LSTAR_, v->lstar);
    wrmsr(MSR_CSTAR_, v->cstar);
    wrmsr(MSR_FMASK_, v->fmask);
    wrmsr(MSR_KGSBASE, v->kgsbase);
    if (vmx.proc2 & PROC2_RDTSCP) {
        v->h_tsc_aux = rdmsr(MSR_TSC_AUX);
        wrmsr(MSR_TSC_AUX, v->tsc_aux);
    }
    fpu_save(current->arch.fx);         /* (the VMM's registers: eager switching keeps them live) */
    fpu_restore(v->fpu);
    if (fpu_xfeatures && v->xcr0 != fpu_xfeatures)
        xsetbv(0, v->xcr0);
    v->loaded = 1;
}

static void vcpu_leave(struct kvm_vcpu *v)
{
    if (!v->loaded)
        return;
    v->loaded = 0;
    if (fpu_xfeatures && v->xcr0 != fpu_xfeatures)
        xsetbv(0, fpu_xfeatures);
    fpu_save(v->fpu);
    fpu_restore(current->arch.fx);
    v->star = rdmsr(MSR_STAR_);
    v->lstar = rdmsr(MSR_LSTAR_);
    v->cstar = rdmsr(MSR_CSTAR_);
    v->fmask = rdmsr(MSR_FMASK_);
    v->kgsbase = rdmsr(MSR_KGSBASE);
    wrmsr(MSR_STAR_, v->h_star);
    wrmsr(MSR_LSTAR_, v->h_lstar);
    wrmsr(MSR_CSTAR_, v->h_cstar);
    wrmsr(MSR_FMASK_, v->h_fmask);
    wrmsr(MSR_KGSBASE, v->h_kgsbase);
    if (vmx.proc2 & PROC2_RDTSCP) {
        v->tsc_aux = rdmsr(MSR_TSC_AUX);
        wrmsr(MSR_TSC_AUX, v->h_tsc_aux);
    }
    if (v->h_ds)
        __asm__ volatile (".byte 0x8e, 0xd8" : : "a"(v->h_ds));    /* mov %ax, %ds */
    if (v->h_es)
        __asm__ volatile (".byte 0x8e, 0xc0" : : "a"(v->h_es));
    struct dtr gd;
    sgdt(&gd);
    gd.limit = (uint16_t)(cpu_gdt_size - 1);    /* (a VM exit leaves it 0xFFFF; cpu.c's table, its TLS slots too) */
    __asm__ volatile (".byte 0x0f, 0x01, 0x10" : : "a"(&gd) : "memory");     /* lgdt (%rax) */
    vmcs_store(v);
}

/* the guest's registers, while loaded (the VMCS's) or not */
uint64_t kvm_reg(struct kvm_vcpu *v, int r)
{
    switch (r) {
    case 0: return v->g.rax;
    case 1: return v->g.rcx;
    case 2: return v->g.rdx;
    case 3: return v->g.rbx;
    case 4: return v->loaded ? vmread(G_RSP) : v->rsp;
    case 5: return v->g.rbp;
    case 6: return v->g.rsi;
    case 7: return v->g.rdi;
    case 8: return v->g.r8;
    case 9: return v->g.r9;
    case 10: return v->g.r10;
    case 11: return v->g.r11;
    case 12: return v->g.r12;
    case 13: return v->g.r13;
    case 14: return v->g.r14;
    case 15: return v->g.r15;
    }
    return 0;
}

void kvm_set_reg(struct kvm_vcpu *v, int r, uint64_t x)
{
    switch (r) {
    case 0: v->g.rax = x; break;
    case 1: v->g.rcx = x; break;
    case 2: v->g.rdx = x; break;
    case 3: v->g.rbx = x; break;
    case 4: if (v->loaded) vmwrite(G_RSP, x); else v->rsp = x; break;
    case 5: v->g.rbp = x; break;
    case 6: v->g.rsi = x; break;
    case 7: v->g.rdi = x; break;
    case 8: v->g.r8 = x; break;
    case 9: v->g.r9 = x; break;
    case 10: v->g.r10 = x; break;
    case 11: v->g.r11 = x; break;
    case 12: v->g.r12 = x; break;
    case 13: v->g.r13 = x; break;
    case 14: v->g.r14 = x; break;
    case 15: v->g.r15 = x; break;
    }
}

/* ---- events into the guest ---- */

#define RFLAGS_TF (1ull << 8)
#define RFLAGS_IF (1ull << 9)
#define RFLAGS_DF (1ull << 10)
#define INTR_STI   1u
#define INTR_MOVSS 2u
#define INTR_NMI   8u

static void queue_exc(struct kvm_vcpu *v, int vec, int has_err, uint32_t err)
{
    if (v->exc_pending)
        return;                         /* (one at a time: the first stands) */
    v->exc_pending = 1;
    v->exc_info = INTR_VALID | INTR_T_HWEXC | (uint32_t)vec | (has_err ? INTR_ERRCODE : 0);
    v->exc_err = err;
}

static void gp(struct kvm_vcpu *v) { queue_exc(v, 13, 1, 0); }
static void ud(struct kvm_vcpu *v) { queue_exc(v, 6, 0, 0); }

static int irq_window(const struct kvm_vcpu *v, uint64_t rflags)
{
    return (rflags & RFLAGS_IF) && !(v->intr_state & (INTR_STI | INTR_MOVSS));
}

/* loaded, interrupts off, just before entry: what is to be delivered now */
/* an interrupt waiting behind the event being injected: the window's exit asked for */
static int more_events(struct kvm_vcpu *v)
{
    return v->irq_pending || v->nmi_pending || v->run->request_interrupt_window ||
           (v->vm->kapic && lapic_pending(v) >= 0) || (v->id == 0 && pic_pending(v->vm) && lapic_accepts_extint(v));
}

static void inject(struct kvm_vcpu *v)
{
    uint32_t proc = vmx.proc;
    uint64_t rflags = vmread(G_RFLAGS);
    v->intr_state = (uint32_t)vmread(G_INTERRUPTIBILITY);
    if (v->reinject_info & INTR_VALID) {         /* cut off by the last exit: again first */
        vmwrite(C_ENTRY_INTR, v->reinject_info & ~(1u << 12));
        vmwrite(C_ENTRY_ERR, v->reinject_err);
        vmwrite(C_ENTRY_LEN, v->reinject_len);
        v->reinject_info = 0;
        if (more_events(v))
            proc |= PROC_INTR_WINDOW;   /* (and the rest after it) */
    } else if (v->exc_pending) {
        vmwrite(C_ENTRY_INTR, v->exc_info);
        vmwrite(C_ENTRY_ERR, v->exc_err);
        vmwrite(C_ENTRY_LEN, 0);
        v->exc_pending = 0;
        if (more_events(v))
            proc |= PROC_INTR_WINDOW;
    } else if (v->nmi_pending) {
        if (v->intr_state & (INTR_STI | INTR_MOVSS | INTR_NMI)) {
            proc |= PROC_NMI_WINDOW;    /* (virtual NMIs: an exit when it can be) */
        } else {
            vmwrite(C_ENTRY_INTR, INTR_VALID | INTR_T_NMI | 2);
            v->nmi_pending = 0;
        }
    } else if (v->id == 0 && pic_pending(v->vm) && lapic_accepts_extint(v)) {
        if (irq_window(v, rflags))      /* (the PIC's: vCPU 0's ExtINT) */
            vmwrite(C_ENTRY_INTR, INTR_VALID | INTR_T_EXT | (uint32_t)pic_ack(v->vm));
        else
            proc |= PROC_INTR_WINDOW;
    } else if (v->irq_pending && (!v->vm->kapic || lapic_accepts_extint(v))) {
        if (irq_window(v, rflags)) {
            vmwrite(C_ENTRY_INTR, INTR_VALID | INTR_T_EXT | (uint32_t)v->irq_vector);
            v->irq_pending = 0;
        } else {
            proc |= PROC_INTR_WINDOW;
        }
    } else if (v->vm->kapic && lapic_pending(v) >= 0) {
        if (irq_window(v, rflags)) {
            int vec = lapic_pending(v);
            vmwrite(C_ENTRY_INTR, INTR_VALID | INTR_T_EXT | (uint32_t)vec);
            lapic_ack(v, vec);
        } else {
            proc |= PROC_INTR_WINDOW;
        }
    } else if (v->run->request_interrupt_window) {
        proc |= PROC_INTR_WINDOW;
    }
    vmwrite(C_PROC, proc);
    /* the APIC timer's next expiry, while the guest runs: the VMX-preemption timer */
    uint32_t pin = vmx.pin;
    if (v->vm->kapic && v->timer_due && vmx.preempt) {
        uint64_t now = clock_ns(), left = v->timer_due > now ? v->timer_due - now : 0;
        uint64_t hz = tsc_rate() ? tsc_rate() : 1000000000ull;
        uint64_t t = (left / 1000) * (hz / 1000) / 1000 + 1;     /* (us: the TSC's kHz) */
        t >>= vmx.preempt_shift;
        vmwrite(C_PREEMPT_TIMER, t > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)t);
        pin |= PIN_PREEMPT;
    }
    vmwrite(C_PIN, pin);
}

/* the instruction that exited is done: past it (TF: its single-step trap after) */
static void skip(struct kvm_vcpu *v)
{
    (void)v;
    vmwrite(G_RIP, vmread(G_RIP) + vmread(R_EXIT_LEN));
    uint32_t st = (uint32_t)vmread(G_INTERRUPTIBILITY);
    if (st & (INTR_STI | INTR_MOVSS))
        vmwrite(G_INTERRUPTIBILITY, st & ~(INTR_STI | INTR_MOVSS));
    if (vmread(G_RFLAGS) & RFLAGS_TF)
        vmwrite(G_PENDING_DBG, vmread(G_PENDING_DBG) | (1u << 14));    /* (BS) */
}

/* ---- CPUID ---- */

static const struct kvm_cpuid_entry2 *cpuid_find(struct kvm_vcpu *v, uint32_t fn, uint32_t idx)
{
    for (int i = 0; i < v->ncpuid; i++) {
        const struct kvm_cpuid_entry2 *e = &v->cpuid[i];
        if (e->function == fn && (!(e->flags & KVM_CPUID_FLAG_SIGNIFCANT_INDEX) || e->index == idx))
            return e;
    }
    return 0;
}

static void do_cpuid(struct kvm_vcpu *v)
{
    uint32_t fn = (uint32_t)v->g.rax, idx = (uint32_t)v->g.rcx;
    uint32_t r[4] = { 0, 0, 0, 0 };
    const struct kvm_cpuid_entry2 *e = cpuid_find(v, fn, idx);
    if (!e) {                           /* (beyond the last basic leaf: Intel gives the last's) */
        const struct kvm_cpuid_entry2 *top = cpuid_find(v, fn & 0x80000000u, 0);
        if (top && fn > top->eax && (fn & 0xC0000000u) != 0x40000000u)
            e = cpuid_find(v, top->eax, idx);
    }
    if (e) {
        r[0] = e->eax;
        r[1] = e->ebx;
        r[2] = e->ecx;
        r[3] = e->edx;
    }
    /* what moves with the guest's own state (as Linux's) */
    if (fn == 1) {
        r[2] &= ~(1u << 27);
        if (v->sregs.cr4 & CR4_OSXSAVE)
            r[2] |= 1u << 27;           /* OSXSAVE */
    } else if (fn == 7 && idx == 0) {
        r[2] &= ~(1u << 4);
        if (v->sregs.cr4 & CR4_PKE)
            r[2] |= 1u << 4;            /* OSPKE */
    } else if (fn == 0xD && (idx == 0 || idx == 1) && e) {
        uint32_t h[4];
        cpuid(0xD, idx, h);             /* (the guest's XCR0 is in: its size) */
        r[1] = h[1];
    }
    v->g.rax = r[0];
    v->g.rbx = r[1];
    v->g.rcx = r[2];
    v->g.rdx = r[3];
}

/* KVM_GET_SUPPORTED_CPUID: the host's, less what is not here */
static void cpuid_filter(uint32_t fn, uint32_t idx, uint32_t r[4])
{
    switch (fn) {
    case 1:
        r[2] &= ~((1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 15) | (1u << 18) |
                  (1u << 24) | (1u << 27));       /* MONITOR VMX SMX EIST TM2 PDCM DCA TSC-deadline OSXSAVE */
        r[2] |= 1u << 31;               /* a hypervisor */
        r[3] &= ~((1u << 22) | (1u << 29) | (1u << 31));   /* ACPI TM PBE (MCE, MCA: their MSRs are here) */
        r[1] &= 0x0000FFFFu;            /* (APIC id, counts: the VMM's) */
        break;
    case 5: case 6: case 0xA: case 0x12: case 0x14: case 0x1B:
        r[0] = r[1] = r[2] = r[3] = 0;  /* MONITOR, power, PMU, SGX, PT, PCONFIG: none */
        break;
    case 7:
        if (idx == 0) {
            r[1] &= ~((1u << 2) | (1u << 12) | (1u << 14) | (1u << 15) | (1u << 25));    /* SGX RDT-M MPX RDT-A PT */
            if (!(vmx.proc2 & PROC2_INVPCID))
                r[1] &= ~(1u << 10);
            r[2] &= ~((1u << 4) | (1u << 5) | (1u << 16) | (1u << 30) | (1u << 22));    /* OSPKE WAITPKG LA57 SGX-LC TME */
            r[3] &= ~((1u << 20) | (1u << 26) | (1u << 27) | (1u << 28) | (1u << 29) | (1u << 31) | (1u << 18) | (1u << 15));
            /* CET-IBT SPEC_CTRL STIBP L1D_FLUSH ARCH_CAPS SSBD PCONFIG hybrid: their MSRs are not here */
        } else {
            r[0] = r[1] = r[2] = r[3] = 0;
        }
        break;
    case 0xD:
        if (idx == 0) {
            r[0] &= (uint32_t)fpu_xfeatures;
            r[3] &= (uint32_t)(fpu_xfeatures >> 32);
        } else if (idx == 1) {
            r[0] &= ~(1u << 3);         /* XSAVES: not here */
            r[1] = r[2] = r[3] = 0;
        } else if (!((fpu_xfeatures >> idx) & 1)) {
            r[0] = r[1] = r[2] = r[3] = 0;
        }
        break;
    case 0x80000001:
        if (!(vmx.proc2 & PROC2_RDTSCP))
            r[3] &= ~(1u << 27);
        break;
    case 0x80000008:
        r[1] = 0;                       /* (IBPB, ... : MSRs not here) */
        break;
    }
}

struct kvm_cpuid2_hdr { uint32_t nent, padding; };

static long get_supported_cpuid(uint64_t arg)
{
    struct kvm_cpuid2_hdr h;
    if (copy_from_user(&h, arg, sizeof h))
        return -EFAULT;
    static struct kvm_cpuid_entry2 out[KVM_CPUID_MAX];
    int n = 0;
    uint32_t r[4], basic, ext;
    cpuid(0, 0, r);
    basic = r[0] < 0x20 ? r[0] : 0x20;
    cpuid(0x80000000, 0, r);
    ext = r[0] < 0x80000008 ? r[0] : 0x80000008;
    for (uint32_t fn = 0; fn <= basic && n < KVM_CPUID_MAX; fn++) {
        int subs = 1, sig = 0;
        if (fn == 4 || fn == 0xB || fn == 0x1F) {
            subs = 8;
            sig = 1;
        } else if (fn == 7) {
            sig = 1;
        } else if (fn == 0xD) {
            subs = 64;
            sig = 1;
        }
        for (int i = 0; i < subs && n < KVM_CPUID_MAX; i++) {
            cpuid(fn, (uint32_t)i, r);
            if (fn == 4 && i > 0 && (r[0] & 31) == 0)
                break;
            if ((fn == 0xB || fn == 0x1F) && i > 0 && ((r[2] >> 8) & 255) == 0)
                break;
            if (fn == 0xD && i > 1 && !((fpu_xfeatures >> i) & 1))
                continue;
            if (fn == 0)
                r[0] = basic;
            cpuid_filter(fn, (uint32_t)i, r);
            struct kvm_cpuid_entry2 *e = &out[n++];
            memset(e, 0, sizeof *e);
            e->function = fn;
            e->index = (uint32_t)i;
            e->flags = sig ? KVM_CPUID_FLAG_SIGNIFCANT_INDEX : 0;
            e->eax = r[0];
            e->ebx = r[1];
            e->ecx = r[2];
            e->edx = r[3];
        }
    }
    if (n + 2 < KVM_CPUID_MAX) {        /* KVM's own leaves: "KVMKVMKVM", no paravirtual features */
        struct kvm_cpuid_entry2 *e = &out[n++];
        memset(e, 0, sizeof *e);
        e->function = 0x40000000;
        e->eax = 0x40000001;
        e->ebx = 0x4b4d564b;
        e->ecx = 0x564b4d56;
        e->edx = 0x4d;
        e = &out[n++];
        memset(e, 0, sizeof *e);
        e->function = 0x40000001;
        e->eax = (1u << 0) | (1u << 3) | (1u << 24);   /* CLOCKSOURCE, CLOCKSOURCE2, CLOCKSOURCE_STABLE_BIT */
    }
    for (uint32_t fn = 0x80000000; fn <= ext && n < KVM_CPUID_MAX; fn++) {
        cpuid(fn, 0, r);
        if (fn == 0x80000000)
            r[0] = ext;
        cpuid_filter(fn, 0, r);
        struct kvm_cpuid_entry2 *e = &out[n++];
        memset(e, 0, sizeof *e);
        e->function = fn;
        e->eax = r[0];
        e->ebx = r[1];
        e->ecx = r[2];
        e->edx = r[3];
    }
    if (h.nent < (uint32_t)n) {
        h.nent = (uint32_t)n;
        copy_to_user(arg, &h, sizeof h);
        return -E2BIG;
    }
    h.nent = (uint32_t)n;
    if (copy_to_user(arg, &h, sizeof h) || copy_to_user(arg + sizeof h, out, (uint64_t)n * sizeof out[0]))
        return -EFAULT;
    return 0;
}

static long set_cpuid2(struct kvm_vcpu *v, uint64_t arg)
{
    struct kvm_cpuid2_hdr h;
    if (copy_from_user(&h, arg, sizeof h))
        return -EFAULT;
    if (h.nent > KVM_CPUID_MAX)
        return -E2BIG;
    if (copy_from_user(v->cpuid, arg + sizeof h, (uint64_t)h.nent * sizeof v->cpuid[0])) {
        v->ncpuid = 0;
        return -EFAULT;
    }
    v->ncpuid = (int)h.nent;
    return 0;
}

static long get_cpuid2(struct kvm_vcpu *v, uint64_t arg)
{
    struct kvm_cpuid2_hdr h;
    if (copy_from_user(&h, arg, sizeof h))
        return -EFAULT;
    if (h.nent < (uint32_t)v->ncpuid) {
        h.nent = (uint32_t)v->ncpuid;
        copy_to_user(arg, &h, sizeof h);
        return -E2BIG;
    }
    h.nent = (uint32_t)v->ncpuid;
    if (copy_to_user(arg, &h, sizeof h) ||
        copy_to_user(arg + sizeof h, v->cpuid, (uint64_t)v->ncpuid * sizeof v->cpuid[0]))
        return -EFAULT;
    return 0;
}

/* ---- MSRs: every one exits; these are the ones a guest has (else #GP) ---- */

static const uint32_t msr_list[] = {
    0x10, 0x1B, 0x3A, 0x8B, 0x174, 0x175, 0x176, 0x179, 0x17A, 0x1A0, 0x277, 0xFE, 0x2FF,
    0x250, 0x258, 0x259, 0x268, 0x269, 0x26A, 0x26B, 0x26C, 0x26D, 0x26E, 0x26F,
    0xC0000080, 0xC0000081, 0xC0000082, 0xC0000083, 0xC0000084, 0xC0000100, 0xC0000101, 0xC0000102,
    0xC0000103, 0x179, 0x17A, 0x17B,
    0x11, 0x12, 0x4B564D00, 0x4B564D01,         /* kvmclock's, old and new */
};
#define NMSR_LIST (sizeof msr_list / sizeof msr_list[0])

static int canonical(uint64_t a)
{
    return (uint64_t)((int64_t)(a << 16) >> 16) == a;
}

static int mtrr_type_ok(uint64_t t)
{
    return t == 0 || t == 1 || t == 4 || t == 5 || t == 6;
}

/* 0, or -1 (#GP); host: the VMM's KVM_GET_MSRS */
static int msr_get(struct kvm_vcpu *v, uint32_t i, uint64_t *val, int host)
{
    (void)host;
    int L = v->loaded;
    switch (i) {
    case 0x10: *val = rdtsc_() + v->tsc_offset; return 0;
    case 0x11: case 0x4B564D00: *val = v->wall_msr; return 0;
    case 0x12: case 0x4B564D01: *val = v->pvclock_msr; return 0;
    case 0x1B: *val = v->apic_base; return 0;
    case 0x3A: *val = 1; return 0;              /* locked, no VMX */
    case 0x8B: case 0x34: case 0x140: case 0x1D9: *val = 0; return 0;
    case 0x179: *val = v->mcg_cap; return 0;
    case 0x17A: *val = v->mcg_status; return 0;
    case 0x17B:
        if (!(v->mcg_cap & MCG_CTL_P))
            return -1;
        *val = v->mcg_ctl;
        return 0;
    case 0x174: *val = L ? vmread(G_SYSENTER_CS) : v->sysenter_cs; return 0;
    case 0x175: *val = L ? vmread(G_SYSENTER_ESP) : v->sysenter_esp; return 0;
    case 0x176: *val = L ? vmread(G_SYSENTER_EIP) : v->sysenter_eip; return 0;
    case 0x1A0: *val = v->misc_enable; return 0;
    case 0x277: *val = L ? vmread(G_PAT) : v->pat; return 0;
    case 0xFE: *val = 0x500 | 8; return 0;      /* fixed, write-combining, 8 variable */
    case 0x2FF: *val = v->mtrr_def; return 0;
    case 0xC0000080: *val = v->sregs.efer; return 0;
    case 0xC0000081: *val = L ? rdmsr(MSR_STAR_) : v->star; return 0;
    case 0xC0000082: *val = L ? rdmsr(MSR_LSTAR_) : v->lstar; return 0;
    case 0xC0000083: *val = L ? rdmsr(MSR_CSTAR_) : v->cstar; return 0;
    case 0xC0000084: *val = L ? rdmsr(MSR_FMASK_) : v->fmask; return 0;
    case 0xC0000100: *val = L ? vmread(SEG_BASE(S_FS)) : v->sregs.fs.base; return 0;
    case 0xC0000101: *val = L ? vmread(SEG_BASE(S_GS)) : v->sregs.gs.base; return 0;
    case 0xC0000102: *val = L ? rdmsr(MSR_KGSBASE) : v->kgsbase; return 0;
    case 0xC0000103:
        if (!(vmx.proc2 & PROC2_RDTSCP))
            return -1;
        *val = L ? rdmsr(MSR_TSC_AUX) : v->tsc_aux;
        return 0;
    }
    if (i == 0x250 || i == 0x258 || i == 0x259 || (i >= 0x268 && i <= 0x26F)) {
        int k = i == 0x250 ? 0 : i == 0x258 ? 1 : i == 0x259 ? 2 : 3 + (int)(i - 0x268);
        *val = v->mtrr[k];
        return 0;
    }
    if (i >= 0x200 && i < 0x210) {
        *val = v->mtrr_var[i - 0x200];
        return 0;
    }
    if (i >= 0x400 && i < 0x400 + 4 * (v->mcg_cap & 0xFF)) {
        *val = v->mce[(i - 0x400) / 4][(i - 0x400) % 4];
        return 0;
    }
    return -1;
}

/* kvmclock (pvclock_vcpu_time_info): how the guest turns its TSC into
   the VM's clock (KVM_GET_CLOCK's): ns = system_time + ((tsc - stamp) << shift) * mul >> 32.
   Written once when enabled, and again after the clock or the TSC offset is set:
   the TSC is the host's, constant (PVCLOCK_TSC_STABLE_BIT). */
struct pvclock {
    uint32_t version, pad0;
    uint64_t tsc_timestamp, system_time;
    uint32_t mul;
    int8_t shift;
    uint8_t flags, pad[2];
};

static void pvclock_scale(uint32_t *mul, int8_t *shift)
{
    uint64_t hz = tsc_rate() ? tsc_rate() : 1000000000ull;
    int sh = 0;
    uint64_t f = hz;                    /* want mul = 2^32 * 1e9 / (hz * 2^sh) in [2^31, 2^32) */
    while (f < 1000000000ull) {         /* (slower than 1 GHz: shift left) */
        f <<= 1;
        sh++;
    }
    while (f >= 2000000000ull) {
        f >>= 1;
        sh--;
    }
    *mul = (uint32_t)((1000000000ull << 32) / f);
    *shift = (int8_t)sh;
}

static void kvm_pvclock_update(struct kvm_vcpu *v)
{
    if (!(v->pvclock_msr & 1))
        return;
    struct pvclock p;
    memset(&p, 0, sizeof p);
    uint32_t ver = 0;
    kvm_read_gpa(v, v->pvclock_msr & ~1ull, &ver, 4);
    ver = (ver | 1) + 1;                /* (even: done) */
    p.version = ver;
    uint64_t t = rdtsc_();
    p.tsc_timestamp = t + v->tsc_offset;
    p.system_time = clock_ns() + v->vm->clock_off;
    pvclock_scale(&p.mul, &p.shift);
    p.flags = 1;                        /* PVCLOCK_TSC_STABLE_BIT */
    if (kvm_write_gpa(v, v->pvclock_msr & ~1ull, &p, sizeof p) < 0)
        v->pvclock_msr = 0;             /* (not in its memory: off, as KVM does) */
}

extern uint64_t boot_epoch, boot_epoch_ns;     /* (syscall.c: the time of day at clock_ns 0) */

/* the wall clock: the host's time when the VM's clock read 0 */
static void pvclock_wall(struct kvm_vcpu *v, uint64_t gpa)
{
    struct { uint32_t version, sec, nsec; } w;
    uint64_t ns = boot_epoch * 1000000000ull + boot_epoch_ns - (uint64_t)v->vm->clock_off;
    w.version = 2;
    w.sec = (uint32_t)(ns / 1000000000ull);
    w.nsec = (uint32_t)(ns % 1000000000ull);
    kvm_write_gpa(v, gpa, &w, sizeof w);
}

static int msr_set(struct kvm_vcpu *v, uint32_t i, uint64_t x, int host)
{
    int L = v->loaded;
    switch (i) {
    case 0x11:
    case 0x4B564D00:                    /* MSR_KVM_WALL_CLOCK(_NEW) */
        v->wall_msr = x;
        if (!host)
            v->pvclock_dirty |= 2;      /* (written before the next entry) */
        return 0;
    case 0x12:
    case 0x4B564D01:                    /* MSR_KVM_SYSTEM_TIME(_NEW) */
        if ((x & 1) && ((x & 0xFFF) & ~1ull) + sizeof(struct pvclock) > 4096)
            return -1;                  /* (in one page, as KVM's) */
        v->pvclock_msr = x;
        v->pvclock_dirty |= 1;
        return 0;
    case 0x10:
        v->tsc_offset = x - rdtsc_();
        v->pvclock_dirty |= 1;
        if (L)
            vmwrite(C_TSC_OFFSET, v->tsc_offset);
        return 0;
    case 0x1B: {
        /* EN (11), EXTD (10: x2APIC, with the APIC here only); the
           SDM's moves: x2APIC to xAPIC only through disabled, disabled to
           x2APIC only through xAPIC, never EXTD without EN */
        uint64_t old = v->apic_base, on = x & (3ull << 10), was = old & (3ull << 10);
        if (on == (1ull << 10) || (x & 0x2FFull) || (x >> 52) || ((on & (1ull << 10)) && !v->vm->kapic))
            return -1;
        if (!host && ((was == (3ull << 10) && on == (1ull << 11)) || (was == 0 && on == (3ull << 10))))
            return -1;
        v->apic_base = x;
        if (on == (3ull << 10) && was != on)
            lapic_x2_enter(v);
        return 0;
    }
    case 0x3A: return host ? 0 : -1;
    case 0x8B: case 0x79: case 0x140: case 0x1D9: return 0;
    case 0x179: if (!host) return -1; v->mcg_cap = x; return 0;
    case 0x17A:
        if (!host && x)
            return -1;
        v->mcg_status = x;
        return 0;
    case 0x17B:
        if (!(v->mcg_cap & MCG_CTL_P) || (x != 0 && x != ~0ull))
            return -1;
        v->mcg_ctl = x;
        return 0;   /* (microcode, debugctl: taken, kept nowhere) */
    case 0x174: if (L) vmwrite(G_SYSENTER_CS, x); else v->sysenter_cs = x; return 0;
    case 0x175:
    case 0x176:
        if (!canonical(x))
            return -1;
        if (L)
            vmwrite(i == 0x175 ? G_SYSENTER_ESP : G_SYSENTER_EIP, x);
        else if (i == 0x175)
            v->sysenter_esp = x;
        else
            v->sysenter_eip = x;
        return 0;
    case 0x1A0: v->misc_enable = x; return 0;
    case 0x277:
        for (int b = 0; b < 8; b++) {
            uint64_t t = (x >> (8 * b)) & 0xFF;
            if (!mtrr_type_ok(t) && t != 7)
                return -1;
        }
        if (L) vmwrite(G_PAT, x); else v->pat = x;
        return 0;
    case 0x2FF:
        if ((x & ~0xCFFull) || !mtrr_type_ok(x & 0xFF))
            return -1;
        v->mtrr_def = x;
        return 0;
    case 0xC0000080: {
        uint64_t ok = EFER_SCE | EFER_LME | EFER_LMA | EFER_NXE;
        if (x & ~ok)
            return -1;
        if (!host) {
            if ((v->sregs.cr0 & CR0_PG) && ((x ^ v->sregs.efer) & EFER_LME))
                return -1;              /* (LME while paging: #GP) */
            x = (x & ~EFER_LMA) | (v->sregs.efer & EFER_LMA);
        }
        v->sregs.efer = x;
        if (L) {
            vmwrite(G_EFER, x);
            vmwrite(C_ENTRY, entry_controls(v));
        }
        return 0;
    }
    case 0xC0000081: if (L) wrmsr(MSR_STAR_, x); else v->star = x; return 0;
    case 0xC0000084: x &= 0xFFFFFFFFull; if (L) wrmsr(MSR_FMASK_, x); else v->fmask = x; return 0;
    case 0xC0000082: case 0xC0000083: case 0xC0000102: case 0xC0000100: case 0xC0000101:
        if (!canonical(x))
            return -1;                  /* (else the host's WRMSR faults) */
        if (i == 0xC0000100) {
            if (L) vmwrite(SEG_BASE(S_FS), x); else v->sregs.fs.base = x;
        } else if (i == 0xC0000101) {
            if (L) vmwrite(SEG_BASE(S_GS), x); else v->sregs.gs.base = x;
        } else if (L) {
            wrmsr(i, x);
        } else if (i == 0xC0000082) {
            v->lstar = x;
        } else if (i == 0xC0000083) {
            v->cstar = x;
        } else {
            v->kgsbase = x;
        }
        return 0;
    case 0xC0000103:
        if (!(vmx.proc2 & PROC2_RDTSCP) || (x >> 32))
            return -1;
        if (L) wrmsr(MSR_TSC_AUX, x); else v->tsc_aux = x;
        return 0;
    }
    if (i == 0x250 || i == 0x258 || i == 0x259 || (i >= 0x268 && i <= 0x26F)) {
        for (int b = 0; b < 8; b++)
            if (!mtrr_type_ok((x >> (8 * b)) & 0xFF))
                return -1;
        int k = i == 0x250 ? 0 : i == 0x258 ? 1 : i == 0x259 ? 2 : 3 + (int)(i - 0x268);
        v->mtrr[k] = x;
        return 0;
    }
    if (i >= 0x200 && i < 0x210) {
        v->mtrr_var[i - 0x200] = x;
        return 0;
    }
    if (i >= 0x400 && i < 0x400 + 4 * (v->mcg_cap & 0xFF)) {
        int b = (int)(i - 0x400) / 4, k = (int)(i - 0x400) % 4;
        if (!host && k == 1 && x)
            return -1;                  /* (a guest clears MCi_STATUS only) */
        v->mce[b][k] = x;
        return 0;
    }
    return -1;
}

struct kvm_msrs_hdr { uint32_t nmsrs, pad; };

/* KVM_GET_MSRS, KVM_SET_MSRS: how many were done (the first one refused stops it) */
static long msrs_io(struct kvm_vcpu *v, uint64_t arg, int set)
{
    struct kvm_msrs_hdr h;
    if (copy_from_user(&h, arg, sizeof h))
        return -EFAULT;
    if (h.nmsrs > 4096)
        return -E2BIG;
    uint32_t n;
    for (n = 0; n < h.nmsrs; n++) {
        struct kvm_msr_entry e;
        uint64_t at = arg + sizeof h + (uint64_t)n * sizeof e;
        if (copy_from_user(&e, at, sizeof e))
            return -EFAULT;
        if (set) {
            if (msr_set(v, e.index, e.data, 1) < 0)
                break;
        } else {
            if (msr_get(v, e.index, &e.data, 1) < 0)
                break;
            if (copy_to_user(at, &e, sizeof e))
                return -EFAULT;
        }
    }
    return n;
}

/* KVM_GET_MSR_INDEX_LIST */
static long msr_index_list(uint64_t arg)
{
    uint32_t n;
    if (copy_from_user(&n, arg, 4))
        return -EFAULT;
    uint32_t have = NMSR_LIST;
    if (copy_to_user(arg, &have, 4))
        return -EFAULT;
    if (n < have)
        return -E2BIG;
    if (copy_to_user(arg + 4, msr_list, sizeof msr_list))
        return -EFAULT;
    return 0;
}

/* ---- control registers (CR0, CR4: every bit but CR0.TS exits; CR8 too) ---- */

#define CR0_OK (CR0_PE | CR0_MP | CR0_EM | CR0_TS | CR0_ET | CR0_NE | CR0_WP | CR0_AM | CR0_NW | CR0_CD | CR0_PG)

static uint64_t cr4_ok(void)
{
    uint64_t m = vmx.cr4_fixed1 & ~(CR4_VMXE | CR4_SMXE | CR4_LA57);
    return m;
}

/* the hardware's CR0: CD and NW never (the host's caching), VMX's fixed bits */
static uint64_t hw_cr0(uint64_t cr0)
{
    return real_cr0(cr0 & ~(CR0_CD | CR0_NW));
}

/* 0 done (loaded), 1: done but PAE paging's PDPTEs to load (left, they are read), -1 #GP */
static int set_cr0(struct kvm_vcpu *v, uint64_t x)
{
    uint64_t old = v->sregs.cr0;
    x |= CR0_ET;
    if ((x >> 32) || (x & ~CR0_OK) || ((x & CR0_PG) && !(x & CR0_PE)) || ((x & CR0_NW) && !(x & CR0_CD)))
        return -1;
    uint64_t efer = v->sregs.efer;
    if ((x & CR0_PG) && !(old & CR0_PG) && (efer & EFER_LME)) {
        if (!(v->sregs.cr4 & CR4_PAE))
            return -1;
        efer |= EFER_LMA;
    } else if (!(x & CR0_PG) && (old & CR0_PG) && (efer & EFER_LMA)) {
        efer &= ~EFER_LMA;
    }
    v->sregs.cr0 = x;
    v->sregs.efer = efer;
    vmwrite(G_CR0, hw_cr0(x));
    vmwrite(C_CR0_SHADOW, x);
    vmwrite(G_EFER, efer);
    vmwrite(C_ENTRY, entry_controls(v));
    if (pae_paging(&v->sregs) && ((x ^ old) & (CR0_PG | CR0_CD | CR0_NW)))
        return 1;
    return 0;
}

static int set_cr4(struct kvm_vcpu *v, uint64_t x)
{
    uint64_t old = v->sregs.cr4;
    if (x & ~cr4_ok())
        return -1;
    if ((v->sregs.efer & EFER_LMA) && !(x & CR4_PAE))
        return -1;
    if ((x & CR4_PCIDE) && !(old & CR4_PCIDE) && ((vmread(G_CR3) & 0xFFF) || !(v->sregs.efer & EFER_LMA)))
        return -1;
    if ((x & CR4_OSXSAVE) && !fpu_xfeatures)
        return -1;
    v->sregs.cr4 = x;
    vmwrite(G_CR4, real_cr4(x));
    vmwrite(C_CR4_SHADOW, x);
    if (pae_paging(&v->sregs) && ((x ^ old) & (CR4_PAE | CR4_PSE | CR4_PGE | CR4_PCIDE | CR4_PKE)))
        return 1;
    return 0;
}

/* a CR exit: 0 go on, 1 leave for the PDPTEs, (exception queued as needed) */
static int do_cr(struct kvm_vcpu *v, uint64_t q)
{
    int cr = (int)(q & 15), type = (int)((q >> 4) & 3), reg = (int)((q >> 8) & 15);
    int r = 0;
    if (type == 0) {                    /* MOV to CR */
        uint64_t x = kvm_reg(v, reg);
        if (cr == 0)
            r = set_cr0(v, x);
        else if (cr == 4)
            r = set_cr4(v, x);
        else if (cr == 8) {
            if (x & ~15ull)
                r = -1;
            else if (v->vm->kapic)
                lapic_set_tpr(v, x);
            else
                v->cr8 = x;
        } else {
            ud(v);
            return 0;
        }
    } else if (type == 1) {             /* MOV from CR (CR8 only exits) */
        if (cr != 8) {
            ud(v);
            return 0;
        }
        kvm_set_reg(v, reg, v->vm->kapic ? lapic_get_tpr(v) : v->cr8);
    } else if (type == 2) {             /* CLTS (TS is the guest's: not seen here) */
        vmwrite(G_CR0, vmread(G_CR0) & ~CR0_TS);
    } else {                            /* LMSW: the low four bits, PE never cleared */
        uint64_t src = (q >> 16) & 15;
        uint64_t x = (v->sregs.cr0 & ~0xEull) | (src & 0xE) | ((src | v->sregs.cr0) & CR0_PE);
        r = set_cr0(v, x);
    }
    if (r < 0) {
        gp(v);
        return 0;
    }
    skip(v);
    return r;
}

/* ---- debug registers: the guest's kept here, never live (DR7 0x400 in the guest) ---- */

static void do_dr(struct kvm_vcpu *v, uint64_t q)
{
    int dr = (int)(q & 7), from = (int)((q >> 4) & 1), reg = (int)((q >> 8) & 15);
    if ((dr == 4 || dr == 5) && (v->sregs.cr4 & (1ull << 3))) {    /* CR4.DE */
        ud(v);
        return;
    }
    if (dr == 4)
        dr = 6;
    if (dr == 5)
        dr = 7;
    if (from) {
        uint64_t x = dr < 4 ? v->dr[dr] : dr == 6 ? (v->dr6 | 0xFFFF0FF0ull) : (v->dr7 | 0x400);
        kvm_set_reg(v, reg, x);
    } else {
        uint64_t x = kvm_reg(v, reg);
        if (dr >= 6 && (x >> 32)) {
            gp(v);
            return;
        }
        if (dr < 4)
            v->dr[dr] = x;
        else if (dr == 6)
            v->dr6 = x;
        else
            v->dr7 = x;
    }
    skip(v);
}

/* ---- XSETBV ---- */

static void do_xsetbv(struct kvm_vcpu *v)
{
    uint64_t x = (v->g.rdx << 32) | (uint32_t)v->g.rax;
    if ((uint32_t)v->g.rcx != 0 || !(x & 1) || (x & ~fpu_xfeatures) ||
        ((x & 4) && !(x & 2)) ||                                   /* AVX without SSE */
        ((x & 0xE0) && (x & 0xE0) != 0xE0) || ((x & 0xE0) && !(x & 4)) ||   /* AVX-512's three, with AVX */
        (((x >> 17) & 3) && ((x >> 17) & 3) != 3)) {               /* AMX's two */
        gp(v);
        return;
    }
    v->xcr0 = x;
    xsetbv(0, x);                       /* (loaded: the guest's is in) */
    skip(v);
}

/* ---- ioeventfds ---- */

static int ioev_hit(struct kvm_vm *vm, int pio, uint64_t addr, int len, uint64_t data)
{
    for (int i = 0; i < KVM_IOEVENTFDS; i++) {
        struct kvm_ioev *e = &vm->ioev[i];
        if (!e->used || e->pio != pio || e->addr != addr || (e->len && e->len != (uint32_t)len))
            continue;
        if (e->match) {
            uint64_t m = len >= 8 ? ~0ull : (1ull << (8 * len)) - 1;
            if ((data & m) != (e->datamatch & m))
                continue;
        }
        eventfd_signal(e->ev);
        return 1;
    }
    return 0;
}

static long set_ioeventfd(struct kvm_vm *vm, uint64_t arg)
{
    struct kvm_ioeventfd a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.flags & ~(uint32_t)(KVM_IOEVENTFD_FLAG_DATAMATCH | KVM_IOEVENTFD_FLAG_PIO | KVM_IOEVENTFD_FLAG_DEASSIGN))
        return -EINVAL;
    if (a.len != 0 && a.len != 1 && a.len != 2 && a.len != 4 && a.len != 8)
        return -EINVAL;
    if (a.addr + a.len < a.addr || ((a.flags & KVM_IOEVENTFD_FLAG_DATAMATCH) && !a.len))
        return -EINVAL;
    int pio = (a.flags & KVM_IOEVENTFD_FLAG_PIO) != 0;
    int match = (a.flags & KVM_IOEVENTFD_FLAG_DATAMATCH) != 0;
    struct file *ev = fd_get(a.fd);
    if (!ev || ev->kind != FILE_EVENTFD)
        return -EINVAL;
    if (a.flags & KVM_IOEVENTFD_FLAG_DEASSIGN) {
        for (int i = 0; i < KVM_IOEVENTFDS; i++) {
            struct kvm_ioev *e = &vm->ioev[i];
            if (e->used && e->ev == ev && e->pio == pio && e->addr == a.addr && e->len == a.len &&
                e->match == match && (!match || e->datamatch == a.datamatch)) {
                file_close(e->ev);
                memset(e, 0, sizeof *e);
                return 0;
            }
        }
        return -ENOENT;
    }
    struct kvm_ioev *slot = 0;
    for (int i = 0; i < KVM_IOEVENTFDS; i++) {
        struct kvm_ioev *e = &vm->ioev[i];
        if (e->used && e->pio == pio && e->addr == a.addr && e->len == a.len && e->match == match &&
            (!match || e->datamatch == a.datamatch))
            return -EEXIST;
        if (!e->used && !slot)
            slot = e;
    }
    if (!slot)
        return -ENOSPC;
    slot->used = 1;
    slot->pio = pio;
    slot->addr = a.addr;
    slot->len = a.len;
    slot->match = match;
    slot->datamatch = a.datamatch;
    slot->ev = file_dup(ev);
    return 0;
}

/* ---- the run loop ---- */

enum { GO = 0, OUT_USER = 1, SLOW = 2 };
enum { SLOW_EPT = 1, SLOW_STRIO, SLOW_PDPTE, SLOW_HLT, SLOW_X2EOI };     /* (SLOW_HLT: only the loop's top: vcpu_wait, kvmclock) */

static volatile uint8_t ept_all_stale[MAXCPU];     /* a VM gone: its EPTP may come again (an INVEPT of all first) */

static int internal_error(struct kvm_vcpu *v, int sub, uint64_t d0, uint64_t d1)
{
    struct kvm_run *run = v->run;
    run->exit_reason = KVM_EXIT_INTERNAL_ERROR;
    run->internal.suberror = (uint32_t)sub;
    run->internal.ndata = 2;
    run->internal.data[0] = d0;
    run->internal.data[1] = d1;
    return OUT_USER;
}

static void io_exit(struct kvm_vcpu *v, int in, int size, int port, uint32_t count)
{
    struct kvm_run *run = v->run;
    run->exit_reason = KVM_EXIT_IO;
    run->io.direction = in ? KVM_EXIT_IO_IN : KVM_EXIT_IO_OUT;
    run->io.size = (uint8_t)size;
    run->io.port = (uint16_t)port;
    run->io.count = count;
    run->io.data_offset = PAGE_SIZE;
}

/* port I/O, not a string one (those leave: they reach guest memory) */
static int do_io(struct kvm_vcpu *v, uint64_t q)
{
    int size = (int)(q & 7) + 1, in = (int)((q >> 3) & 1), port = (int)(q >> 16) & 0xFFFF;
    if (q & 16)
        return SLOW;
    if (size != 1 && size != 2 && size != 4) {
        ud(v);
        return GO;
    }
    if (v->vm->full && size == 1) {    /* the PIC's, ELCR's, the PIT's and port 0x61: here */
        uint32_t val = (uint32_t)v->g.rax;
        if (pic_port(v->vm, port, in, &val)) {
            if (in)
                v->g.rax = (v->g.rax & ~0xFFull) | (val & 0xFF);
            skip(v);
            return GO;
        }
    }
    if (!in) {
        uint64_t d = v->g.rax;
        if (ioev_hit(v->vm, 1, (uint64_t)port, size, d)) {
            skip(v);
            return GO;
        }
        memcpy(v->pio, &d, (uint64_t)size);
    } else {
        v->io_in_pending = 1;
        v->io_string = 0;
        v->io_size = size;
    }
    io_exit(v, in, size, port, 1);
    skip(v);
    return OUT_USER;
}

/* one entry and its exit, loaded (interrupts off, the lock held around it) */
static int enter_once(struct kvm_vcpu *v)
{
    struct kvm_vm *vm = v->vm;
    struct kvm_run *run = v->run;
    int c = cpu_index();
    if (vm->kapic) {
        uint64_t now = clock_ns();
        lapic_timer_check(v, now);
        pit_check(vm, now);
    }
    if (ept_all_stale[c]) {
        invept(2, 0);
        ept_all_stale[c] = 0;
        v->seen_cpu = c;
        v->seen_gen = vm->ept_gen;
    }
    if (v->seen_cpu != c || v->seen_gen != vm->ept_gen) {
        invept(vmx.invept_single ? 1 : 2, vm->eptp);
        v->seen_cpu = c;
        v->seen_gen = vm->ept_gen;
    }
    inject(v);
    v->in_guest = 1;
    bkl_unlock();
    int fail = vmx_run(&v->g, v->launched);
    v->in_guest = 0;
    bkl_lock();
    if (fail) {
        uint64_t err = vmread(R_INSN_ERROR);
        kprintf("kvm: VM entry failed (VM-instruction error %llu)\n", (unsigned long long)err);
        run->exit_reason = KVM_EXIT_FAIL_ENTRY;
        run->fail_entry.hardware_entry_failure_reason = 0x80000000ull | err;
        run->fail_entry.cpu = (uint32_t)c;
        return OUT_USER;
    }
    v->launched = 1;
    uint32_t reason = (uint32_t)vmread(R_EXIT_REASON);
    if (reason & (1u << 31)) {          /* the guest's state refused at entry */
        run->exit_reason = KVM_EXIT_FAIL_ENTRY;
        run->fail_entry.hardware_entry_failure_reason = reason & 0xFFFF;
        run->fail_entry.cpu = (uint32_t)c;
        return OUT_USER;
    }
    uint32_t idt = (uint32_t)vmread(R_IDT_INFO);
    if (idt & INTR_VALID) {             /* an event's delivery cut off: delivered again */
        v->reinject_info = idt;
        v->reinject_err = (uint32_t)vmread(R_IDT_ERR);
        v->reinject_len = (uint32_t)vmread(R_EXIT_LEN);
    }
    uint64_t q = vmread(R_QUAL);
    switch (reason & 0xFFFF) {
    case X_EXTINT:
        __asm__ volatile ("sti\n\tnop\n\tcli" ::: "memory");     /* (the host's: taken now) */
        return GO;
    case X_EXCEPTION: {
        uint32_t info = (uint32_t)vmread(R_EXIT_INTR);
        int vec = (int)(info & 255), type = (int)((info >> 8) & 7);
        if ((info & (1u << 12)) && vec != 8 && !(idt & INTR_VALID))
            vmwrite(G_INTERRUPTIBILITY, vmread(G_INTERRUPTIBILITY) | INTR_NMI);   /* (unblocked by an IRET that faulted) */
        if (type == 2) {                /* a host NMI */
            __asm__ volatile ("int $2" ::: "memory");
            return GO;
        }
        if (vec == 1) {                 /* #DB: the guest's own (DR6 as the hardware gave it) */
            v->dr6 = (v->dr6 & ~0x600Full) | (q & 0x600F);
            queue_exc(v, 1, 0, 0);
            return GO;
        }
        if (vec == 17) {
            queue_exc(v, 17, 1, (uint32_t)vmread(R_EXIT_INTR_ERR));
            return GO;
        }
        return internal_error(v, 4, reason, info);
    }
    case X_TRIPLE:
        if (kprintf_ratelimit())        /* (a guest's crash: where, and what it was taking) */
            kprintf("kvm: pid %d: vCPU %d triple fault at %#llx (cs %#llx, idt info %#llx, cr2 %#llx)\n",
                    current->pid, v->id, (unsigned long long)vmread(G_RIP), (unsigned long long)vmread(G_CS_SEL),
                    (unsigned long long)vmread(R_IDT_INFO), (unsigned long long)v->g.cr2);
        run->exit_reason = KVM_EXIT_SHUTDOWN;
        return OUT_USER;
    case X_INTR_WINDOW:
        if (!v->irq_pending && !v->nmi_pending && run->request_interrupt_window &&
            !(vm->kapic && lapic_pending(v) >= 0) && !(v->id == 0 && pic_pending(vm))) {
            run->exit_reason = KVM_EXIT_IRQ_WINDOW_OPEN;
            return OUT_USER;
        }
        return GO;
    case X_NMI_WINDOW:
        return GO;
    case X_CPUID:
        do_cpuid(v);
        skip(v);
        return GO;
    case X_HLT:
        skip(v);
        if (v->nmi_pending || (v->irq_pending && irq_window(v, vmread(G_RFLAGS))))
            return GO;
        if (v->vm->kapic) {             /* (the APIC here: it waits here, for an interrupt, its timer or a signal) */
            v->mp_state = 3;
            v->slow = SLOW_HLT;
            return SLOW;
        }
        run->exit_reason = KVM_EXIT_HLT;
        return OUT_USER;
    case X_PREEMPT_TIMER:
        return GO;                      /* (the APIC timer is looked at before the next entry) */
    case X_INVD: case X_WBINVD: case X_PAUSE:
        skip(v);
        return GO;
    case X_RDPMC:
        gp(v);
        return GO;
    case X_VMCALL:
        v->g.rax = (uint64_t)-1000;     /* -KVM_ENOSYS: no hypercalls */
        skip(v);
        return GO;
    case X_GETSEC: case X_RSM: case X_VMCLEAR: case X_VMLAUNCH: case X_VMPTRLD: case X_VMPTRST: case X_VMREAD:
    case X_VMRESUME: case X_VMWRITE: case X_VMXOFF: case X_VMXON: case X_INVEPT: case X_INVVPID: case X_VMFUNC:
    case X_MWAIT: case X_MONITOR: case X_ENCLS: case X_XSAVES: case X_XRSTORS: case X_UMWAIT: case X_TPAUSE:
    case X_INVPCID: case X_RDTSCP:
        ud(v);
        return GO;
    case X_CR:
        if (do_cr(v, q) == 1) {
            v->slow = SLOW_PDPTE;
            return SLOW;
        }
        return GO;
    case X_DR:
        do_dr(v, q);
        return GO;
    case X_IO: {
        int r = do_io(v, q);
        if (r == SLOW) {
            v->slow = SLOW_STRIO;
            v->slow_qual = q;
            v->slow_info = (uint32_t)vmread(R_INSN_INFO);
            v->slow_len = (uint32_t)vmread(R_EXIT_LEN);
        }
        return r;
    }
    case X_RDMSR: {
        uint64_t x;
        uint32_t m = (uint32_t)v->g.rcx;
        if (v->vm->kapic && m >= 0x800 && m <= 0x8FF ? lapic_x2_rdmsr(v, m, &x) < 0 : msr_get(v, m, &x, 0) < 0) {
            gp(v);
            return GO;
        }
        v->g.rax = (uint32_t)x;
        v->g.rdx = x >> 32;
        skip(v);
        return GO;
    }
    case X_WRMSR:
        if (v->vm->kapic && (uint32_t)v->g.rcx >= 0x800 && (uint32_t)v->g.rcx <= 0x8FF) {
            int e = lapic_x2_wrmsr(v, (uint32_t)v->g.rcx, (v->g.rdx << 32) | (uint32_t)v->g.rax);
            if (e < 0) {
                gp(v);
                return GO;
            }
            skip(v);
            if (e == 0)
                return GO;
            v->x2_eoi = e;              /* (a level vector's EOI: the IOAPIC told off the CPU, as the MMIO one's) */
            v->slow = SLOW_X2EOI;
            return SLOW;
        }
        if (msr_set(v, (uint32_t)v->g.rcx, (v->g.rdx << 32) | (uint32_t)v->g.rax, 0) < 0) {
            gp(v);
            return GO;
        }
        skip(v);
        if (v->pvclock_dirty) {         /* (kvmclock's page: written at once, off the CPU, before the guest reads it) */
            v->slow = SLOW_HLT;         /* (SLOW_HLT with mp_state 0: nothing but the loop's top) */
            return SLOW;
        }
        return GO;
    case X_XSETBV:
        do_xsetbv(v);
        return GO;
    case X_EPT_VIOLATION:
        if ((q & (1u << 12)) && !(idt & INTR_VALID))
            vmwrite(G_INTERRUPTIBILITY, vmread(G_INTERRUPTIBILITY) | INTR_NMI);
        v->slow = SLOW_EPT;
        v->slow_qual = q;
        v->slow_gpa = vmread(R_GUEST_PHYS);
        return SLOW;
    }
    return internal_error(v, 4, reason, (uint64_t)c);   /* KVM_INTERNAL_ERROR_UNEXPECTED_EXIT_REASON */
}

/* the guest's linear memory (v not loaded): 0, or -1 not mapped */
static int lin_copy(struct kvm_vcpu *v, uint64_t la, void *buf, uint64_t n, int write)
{
    while (n) {
        uint64_t gpa, take = PAGE_SIZE - (la & (PAGE_SIZE - 1));
        if (take > n)
            take = n;
        if (kvm_gva_to_gpa(v, la, write, &gpa) < 0)
            return -1;
        if (gpa_copy(v, gpa, buf, take, write) < 0)
            return -1;
        la += take;
        buf = (uint8_t *)buf + take;
        n -= take;
    }
    return 0;
}

static int long_mode(const struct kvm_vcpu *v)
{
    return (v->sregs.efer & EFER_LMA) && v->sregs.cs.l;
}

/* a string port I/O's chunk (not loaded): OUTS's data to the VMM now, INS's taken at the next KVM_RUN */
static int string_io(struct kvm_vcpu *v)
{
    uint64_t q = v->slow_qual;
    int size = (int)(q & 7) + 1, in = (int)((q >> 3) & 1), rep = (int)((q >> 5) & 1), port = (int)(q >> 16) & 0xFFFF;
    int asz;                            /* the address size: 0 16, 1 32, 2 64 */
    if (rdmsr(MSR_VMX_BASIC) & (1ull << 54))
        asz = (int)((v->slow_info >> 7) & 7);
    else
        asz = long_mode(v) ? 2 : v->sregs.cs.db ? 1 : 0;
    uint64_t mask = asz == 0 ? 0xFFFF : asz == 1 ? 0xFFFFFFFFull : ~0ull;
    uint64_t count = rep ? (v->g.rcx & mask) : 1;
    if (!count) {
        v->rip += v->slow_len;
        return GO;
    }
    if (count > PAGE_SIZE / (uint64_t)size)
        count = PAGE_SIZE / (uint64_t)size;
    int df = (v->rflags & RFLAGS_DF) != 0;
    if (df)
        count = 1;                      /* (backwards: one at a time) */
    const struct kvm_segment *seg;
    if (in) {
        seg = &v->sregs.es;
    } else {
        int s = (rdmsr(MSR_VMX_BASIC) & (1ull << 54)) ? (int)((v->slow_info >> 15) & 7) : S_DS;
        const struct kvm_segment *t[6] = { &v->sregs.es, &v->sregs.cs, &v->sregs.ss, &v->sregs.ds, &v->sregs.fs,
                                           &v->sregs.gs };
        seg = t[s < 6 ? s : S_DS];
    }
    uint64_t off = (in ? v->g.rdi : v->g.rsi) & mask;
    uint64_t base = (long_mode(v) && seg != &v->sregs.fs && seg != &v->sregs.gs) ? 0 : seg->base;
    uint64_t la = base + off;
    if (!long_mode(v))
        la &= 0xFFFFFFFFull;
    v->io_string = 1;
    v->io_size = size;
    v->io_count = (int)count;
    v->io_rep = rep;
    v->io_df = df;
    v->io_addr = la;
    v->io_mask = mask;
    if (in) {
        v->io_in_pending = 1;
    } else {
        if (lin_copy(v, la, v->pio, count * (uint64_t)size, 0) < 0)
            return internal_error(v, KVM_INTERNAL_ERROR_EMULATION, la, 0);
        uint64_t delta = count * (uint64_t)size;
        v->g.rsi = (v->g.rsi & ~mask) | ((df ? v->g.rsi - delta : v->g.rsi + delta) & mask);
        if (rep)
            v->g.rcx = (v->g.rcx & ~mask) | ((v->g.rcx - count) & mask);
        if (!rep || !(v->g.rcx & mask))
            v->rip += v->slow_len;
    }
    io_exit(v, in, size, port, (uint32_t)count);
    return OUT_USER;
}

static void mmio_store(struct kvm_vcpu *v, uint64_t d);
static void vcpu_reset(struct kvm_vcpu *v);

/* what the VMM gave for the last exit, taken (not loaded) */
static int complete(struct kvm_vcpu *v)
{
    if (v->io_in_pending) {
        v->io_in_pending = 0;
        if (!v->io_string) {
            uint64_t d = 0;
            memcpy(&d, v->pio, (uint64_t)v->io_size);
            if (v->io_size == 4)
                v->g.rax = d;           /* (a 32-bit result: the top half cleared) */
            else
                v->g.rax = (v->g.rax & ~((1ull << (8 * v->io_size)) - 1)) | d;
            return 0;
        }
        uint64_t n = (uint64_t)v->io_count * (uint64_t)v->io_size, mask = v->io_mask;
        if (lin_copy(v, v->io_addr, v->pio, n, 1) < 0)
            return -1;
        v->g.rdi = (v->g.rdi & ~mask) | ((v->io_df ? v->g.rdi - n : v->g.rdi + n) & mask);
        if (v->io_rep)
            v->g.rcx = (v->g.rcx & ~mask) | ((v->g.rcx - (uint64_t)v->io_count) & mask);
        if (!v->io_rep || !(v->g.rcx & mask))
            v->rip += v->slow_len;
        return 0;
    }
    if (v->mmio_read_pending) {
        v->mmio_read_pending = 0;
        uint64_t d = 0;
        memcpy(&d, v->run->mmio.data, (uint64_t)v->mmio_len);
        mmio_store(v, d);
    }
    return 0;
}

/* an MMIO read's value into its register (v->mmio_*), and past the instruction */
static void mmio_store(struct kvm_vcpu *v, uint64_t d)
{
    {
        if (v->mmio_sext && v->mmio_len < 8) {
            int sh = 64 - 8 * v->mmio_len;
            d = (uint64_t)((int64_t)(d << sh) >> sh);
        }
        int r = v->mmio_reg;
        if (r >= 16) {                  /* AH, CH, DH, BH */
            uint64_t o = kvm_reg(v, r - 16);
            kvm_set_reg(v, r - 16, (o & ~0xFF00ull) | ((d & 0xFF) << 8));
        } else if (v->mmio_dlen == 1 || v->mmio_dlen == 2) {
            uint64_t m = (1ull << (8 * v->mmio_dlen)) - 1, o = kvm_reg(v, r);
            kvm_set_reg(v, r, (o & ~m) | (d & m));
        } else if (v->mmio_dlen == 4) {
            kvm_set_reg(v, r, d & 0xFFFFFFFFull);
        } else {
            kvm_set_reg(v, r, d);
        }
        v->rip = v->mmio_next_rip;
        v->intr_state &= ~(INTR_STI | INTR_MOVSS);
    }
}

static int coalesced_write(struct kvm_vm *vm, uint64_t gpa, int len, uint64_t data);

static void past_emulated(struct kvm_vcpu *v, uint64_t rip)
{
    v->rip = rip;
    v->intr_state &= ~(INTR_STI | INTR_MOVSS);
}

/* an exit that needs guest memory, handled with v not loaded (it may sleep) */
static int slow(struct kvm_vcpu *v)
{
    int k = v->slow;
    v->slow = 0;
    if (k == SLOW_PDPTE) {
        if (load_pdptes(v) < 0)
            gp(v);
        return GO;
    }
    if (k == SLOW_STRIO)
        return string_io(v);
    if (k == SLOW_HLT)
        return GO;                      /* (vcpu_wait at the loop's top) */
    if (k == SLOW_X2EOI) {
        int e = v->x2_eoi;
        if (v->vm->full) {
            ioapic_eoi(v->vm, e - 1);
            return GO;
        }
        v->run->exit_reason = KVM_EXIT_IOAPIC_EOI;
        v->run->eoi.vector = (uint8_t)(e - 1);
        return OUT_USER;
    }
    /* SLOW_EPT */
    uint64_t gpa = v->slow_gpa, q = v->slow_qual;
    if (v->vm->kapic && (v->apic_base & (3ull << 10)) == (1ull << 11) &&
        (gpa & ~0xFFFull) == (v->apic_base & ~0xFFFull)) {     /* (an x2APIC has no MMIO window) */
        struct kvm_mmio_op op;          /* the local APIC's registers: here */
        int n = kvm_decode_mmio(v, &op);
        if (n <= 0)
            return internal_error(v, KVM_INTERNAL_ERROR_EMULATION, gpa, v->rip);
        uint32_t off = (uint32_t)(gpa & 0xFFF);
        if (op.is_write) {
            int e = lapic_write(v, off & ~3u, (uint32_t)op.data);
            past_emulated(v, kvm_mmio_after(v, &op, n));
            if (e > 0 && v->vm->full) {
                ioapic_eoi(v->vm, e - 1);       /* (the IOAPIC is here: its remote IRR) */
            } else if (e > 0) {         /* a level vector's EOI: the VMM's IOAPIC to know */
                v->run->exit_reason = KVM_EXIT_IOAPIC_EOI;
                v->run->eoi.vector = (uint8_t)(e - 1);
                return OUT_USER;
            }
            return GO;
        }
        uint32_t val;
        lapic_read(v, off & ~3u, &val);
        v->mmio_reg = op.reg;
        v->mmio_len = op.len;
        v->mmio_sext = op.sext;
        v->mmio_dlen = op.dlen;
        v->mmio_next_rip = v->rip + (uint64_t)n;
        mmio_store(v, (uint64_t)(val >> (8 * (off & 3))));
        return GO;
    }
    if (v->vm->full && gpa >= v->vm->ioapic.base_address && gpa < v->vm->ioapic.base_address + 0x100) {
        struct kvm_mmio_op op;          /* the IOAPIC's registers: here */
        int n = kvm_decode_mmio(v, &op);
        if (n <= 0)
            return internal_error(v, KVM_INTERNAL_ERROR_EMULATION, gpa, v->rip);
        uint32_t val = (uint32_t)op.data;
        ioapic_mmio(v->vm, gpa & ~3ull, op.is_write, &val);
        if (op.is_write) {
            past_emulated(v, kvm_mmio_after(v, &op, n));
            return GO;
        }
        v->mmio_reg = op.reg;
        v->mmio_len = op.len;
        v->mmio_sext = op.sext;
        v->mmio_dlen = op.dlen;
        v->mmio_next_rip = v->rip + (uint64_t)n;
        mmio_store(v, (uint64_t)(val >> (8 * (gpa & 3))));
        return GO;
    }
    int r = ept_fault(v, gpa, (q & 2) != 0);
    if (r <= 0)
        return r;                       /* (0: GO; <0: the VMM's memory gone) */
    if (q & 4)                          /* code from MMIO: not here */
        return internal_error(v, KVM_INTERNAL_ERROR_EMULATION, gpa, v->rip);
    struct kvm_mmio_op op;
    int n = kvm_decode_mmio(v, &op);
    if (n <= 0)
        return internal_error(v, KVM_INTERNAL_ERROR_EMULATION, gpa, v->rip);
    struct kvm_run *run = v->run;
    run->exit_reason = KVM_EXIT_MMIO;
    run->mmio.phys_addr = gpa;
    run->mmio.len = (uint32_t)op.len;
    run->mmio.is_write = (uint8_t)op.is_write;
    memset(run->mmio.data, 0, 8);
    if (op.is_write) {
        memcpy(run->mmio.data, &op.data, (uint64_t)op.len);
        past_emulated(v, kvm_mmio_after(v, &op, n));
        if (ioev_hit(v->vm, 0, gpa, op.len, op.data) || coalesced_write(v->vm, gpa, op.len, op.data))
            return GO;
        return OUT_USER;
    }
    v->mmio_read_pending = 1;
    v->mmio_reg = op.reg;
    v->mmio_len = op.len;
    v->mmio_sext = op.sext;
    v->mmio_dlen = op.dlen;
    v->mmio_next_rip = v->rip + (uint64_t)n;
    v->intr_state &= ~(INTR_STI | INTR_MOVSS);
    return OUT_USER;
}

void kvm_kick(struct kvm_vcpu *v)
{
    if (v->in_guest && v->cpu >= 0 && v->cpu != cpu_index())
        apic_send_ipi(cpus[v->cpu].apic_id, VEC_RESCHED);      /* (any interrupt: a VM exit) */
    if (v->blocked)
        wakeup(v);
}

/* a SIPI: the vCPU from INIT's state, at vector << 12 in real mode */
static void sipi_start(struct kvm_vcpu *v)
{
    uint64_t apic_base = v->apic_base;
    vcpu_reset(v);
    v->apic_base = apic_base;
    v->sregs.cs.selector = (uint16_t)(v->sipi_vector << 8);
    v->sregs.cs.base = (uint64_t)v->sipi_vector << 12;
    v->rip = 0;
    v->sipi_pending = 0;
    v->mp_state = 0;
}

/* (split irqchip) until the vCPU may run: halted, until an interrupt it
   takes, an NMI or its timer; waiting for INIT/SIPI, until the SIPI. 0, or
   -EINTR for a signal (KVM_RUN returns; the state stays) */
static int vcpu_wait(struct kvm_vcpu *v)
{
    for (;;) {
        uint64_t now = clock_ns();
        if (v->mp_state == 1 || v->mp_state == 2) {
            if (v->sipi_pending) {
                sipi_start(v);
                return 0;
            }
        } else if (v->mp_state == 3) {
            lapic_timer_check(v, now);
            pit_check(v->vm, now);
            int extint = (v->irq_pending || (v->id == 0 && pic_pending(v->vm))) && lapic_accepts_extint(v);
            if (v->nmi_pending || ((v->rflags & RFLAGS_IF) && (lapic_pending(v) >= 0 || extint))) {
                v->mp_state = 0;
                return 0;
            }
        } else {
            return 0;
        }
        if (signal_pending(current) || v->run->immediate_exit)
            return -EINTR;
        uint64_t tick = 0, due = 0;
        if (v->mp_state == 3) {         /* (its APIC timer, or the PIT's next edge: the nearer) */
            due = v->timer_due;
            if (v->vm->pit_irq_due && (!due || v->vm->pit_irq_due < due))
                due = v->vm->pit_irq_due;
        }
        if (due) {
            uint64_t d = due > now ? due - now : 0;
            tick = ticks_after((int64_t)(d / 1000000000ull), (int64_t)(d % 1000000000ull));
        }
        v->blocked = 1;
        int r = tick ? sleep_until(v, tick) : sleep_on(v);
        v->blocked = 0;
        if (r < 0 && signal_pending(current))
            return -EINTR;
    }
}

static long vcpu_run(struct kvm_vcpu *v)
{
    struct kvm_run *run = v->run;
    long ret = 0;
    if (!vmx.ok)
        return -EOPNOTSUPP;
    if ((ret = vmx_cpu_on()) < 0)
        return ret;
    if (complete(v) < 0) {
        internal_error(v, KVM_INTERNAL_ERROR_EMULATION, v->io_addr, v->rip);
        goto out;
    }
    for (;;) {
        if (run->immediate_exit || signal_pending(current)) {
            run->exit_reason = KVM_EXIT_INTR;
            ret = -EINTR;
            break;
        }
        if (v->pvclock_dirty) {         /* (guest memory: here, not with the VMCS loaded) */
            if (v->pvclock_dirty & 2)
                pvclock_wall(v, v->wall_msr);
            v->pvclock_dirty = 0;
            kvm_pvclock_update(v);
        }
        if (v->vm->kapic && v->mp_state && vcpu_wait(v) < 0) {
            run->exit_reason = KVM_EXIT_INTR;
            ret = -EINTR;
            break;
        }
        if (this_cpu->need_resched)
            yield();
        if ((ret = vmx_cpu_on()) < 0)   /* (perhaps on another CPU now) */
            break;
        vcpu_enter(v);
        int r;
        for (;;) {
            r = enter_once(v);
            if (r != GO || this_cpu->need_resched || signal_pending(current))
                break;
        }
        vcpu_leave(v);
        if (r == SLOW)
            r = slow(v);
        if (r == OUT_USER) {
            ret = 0;
            break;
        }
        if (r < 0) {
            ret = r;
            break;
        }
    }
out:
    run->if_flag = (v->rflags & RFLAGS_IF) != 0;
    run->ready_for_interrupt_injection = irq_window(v, v->rflags) && !v->irq_pending &&
                                         (!v->vm->kapic || lapic_accepts_extint(v));
    run->cr8 = v->vm->kapic ? lapic_get_tpr(v) : v->cr8;
    run->apic_base = v->apic_base;
    return ret;
}

/* ---- registers for the VMM ---- */

static void get_regs(struct kvm_vcpu *v, struct kvm_regs *r)
{
    r->rax = v->g.rax; r->rbx = v->g.rbx; r->rcx = v->g.rcx; r->rdx = v->g.rdx;
    r->rsi = v->g.rsi; r->rdi = v->g.rdi; r->rsp = v->rsp; r->rbp = v->g.rbp;
    r->r8 = v->g.r8; r->r9 = v->g.r9; r->r10 = v->g.r10; r->r11 = v->g.r11;
    r->r12 = v->g.r12; r->r13 = v->g.r13; r->r14 = v->g.r14; r->r15 = v->g.r15;
    r->rip = v->rip;
    r->rflags = v->rflags | 2;
}

static void set_regs(struct kvm_vcpu *v, const struct kvm_regs *r)
{
    v->g.rax = r->rax; v->g.rbx = r->rbx; v->g.rcx = r->rcx; v->g.rdx = r->rdx;
    v->g.rsi = r->rsi; v->g.rdi = r->rdi; v->rsp = r->rsp; v->g.rbp = r->rbp;
    v->g.r8 = r->r8; v->g.r9 = r->r9; v->g.r10 = r->r10; v->g.r11 = r->r11;
    v->g.r12 = r->r12; v->g.r13 = r->r13; v->g.r14 = r->r14; v->g.r15 = r->r15;
    v->rip = r->rip;
    v->rflags = (r->rflags | 2) & 0x3F7FD7ull;  /* (the defined flags; VM, RF as given) */
}

static long set_sregs(struct kvm_vcpu *v, const struct kvm_sregs *s)
{
    if ((s->cr0 >> 32) || (s->cr0 & ~CR0_OK) || ((s->cr0 & CR0_PG) && !(s->cr0 & CR0_PE)))
        return -EINVAL;
    if (s->cr4 & ~cr4_ok())
        return -EINVAL;
    if (s->efer & ~(EFER_SCE | EFER_LME | EFER_LMA | EFER_NXE))
        return -EINVAL;
    if (((s->efer & EFER_LMA) != 0) != ((s->efer & EFER_LME) && (s->cr0 & CR0_PG)))
        return -EINVAL;
    if ((s->efer & EFER_LMA) && !(s->cr4 & CR4_PAE))
        return -EINVAL;
    if ((s->cr8 >> 4) || (s->cr4 & CR4_OSXSAVE && !fpu_xfeatures))
        return -EINVAL;
    if (!canonical(s->fs.base) || !canonical(s->gs.base) || !canonical(s->tr.base) || !canonical(s->ldt.base) ||
        !canonical(s->gdt.base) || !canonical(s->idt.base))
        return -EINVAL;
    v->sregs = *s;
    v->sregs.cr0 |= CR0_ET;
    v->cr8 = s->cr8;
    v->apic_base = s->apic_base;
    if (s->interrupt_bitmap[0] | s->interrupt_bitmap[1] | s->interrupt_bitmap[2] | s->interrupt_bitmap[3]) {
        for (int i = 0; i < 256; i++)   /* (a pending interrupt, as migration gives it) */
            if ((s->interrupt_bitmap[i / 64] >> (i % 64)) & 1) {
                v->irq_pending = 1;
                v->irq_vector = i;
                break;
            }
    }
    if (pae_paging(&v->sregs) && load_pdptes(v) < 0)
        memset(v->pdpte, 0, sizeof v->pdpte);
    return 0;
}

static void get_sregs(struct kvm_vcpu *v, struct kvm_sregs *s)
{
    *s = v->sregs;
    s->cr8 = v->cr8;
    s->apic_base = v->apic_base;
    memset(s->interrupt_bitmap, 0, sizeof s->interrupt_bitmap);
    if (v->irq_pending)
        s->interrupt_bitmap[v->irq_vector / 64] |= 1ull << (v->irq_vector % 64);
}

/* FXSAVE's layout is the first 512 bytes of either area */
static void get_fpu(struct kvm_vcpu *v, struct kvm_fpu *f)
{
    const uint8_t *a = v->fpu;
    memset(f, 0, sizeof *f);
    memcpy(&f->fcw, a + 0, 2);
    memcpy(&f->fsw, a + 2, 2);
    f->ftwx = a[4];
    memcpy(&f->last_opcode, a + 6, 2);
    memcpy(&f->last_ip, a + 8, 8);
    memcpy(&f->last_dp, a + 16, 8);
    memcpy(&f->mxcsr, a + 24, 4);
    for (int i = 0; i < 8; i++)
        memcpy(f->fpr[i], a + 32 + 16 * i, 16);
    memcpy(f->xmm, a + 160, 256);
}

static void set_fpu(struct kvm_vcpu *v, const struct kvm_fpu *f)
{
    uint8_t *a = v->fpu;
    memcpy(a + 0, &f->fcw, 2);
    memcpy(a + 2, &f->fsw, 2);
    a[4] = f->ftwx;
    memcpy(a + 6, &f->last_opcode, 2);
    memcpy(a + 8, &f->last_ip, 8);
    memcpy(a + 16, &f->last_dp, 8);
    uint32_t mx = f->mxcsr & fpu_mxcsr_mask;
    memcpy(a + 24, &mx, 4);
    for (int i = 0; i < 8; i++)
        memcpy(a + 32 + 16 * i, f->fpr[i], 16);
    memcpy(a + 160, f->xmm, 256);
    if (fpu_xfeatures)                  /* (x87 and SSE as given: their XSTATE_BV bits) */
        a[512] |= 3;
}

static void get_events(struct kvm_vcpu *v, struct kvm_vcpu_events *e)
{
    memset(e, 0, sizeof *e);
    uint32_t ri = v->reinject_info;
    if (ri & INTR_VALID) {
        uint32_t type = (ri >> 8) & 7;
        if (type == 3 || type == 6 || type == 5) {
            e->exception.injected = 1;
            e->exception.nr = (uint8_t)ri;
            e->exception.has_error_code = (ri & INTR_ERRCODE) != 0;
            e->exception.error_code = v->reinject_err;
        } else if (type == 0 || type == 4) {
            e->interrupt.injected = 1;
            e->interrupt.nr = (uint8_t)ri;
            e->interrupt.soft = type == 4;
        } else if (type == 2) {
            e->nmi.injected = 1;
        }
    } else if (v->exc_pending) {
        e->exception.injected = 1;
        e->exception.nr = (uint8_t)v->exc_info;
        e->exception.has_error_code = (v->exc_info & INTR_ERRCODE) != 0;
        e->exception.error_code = v->exc_err;
    }
    e->interrupt.shadow = (uint8_t)(v->intr_state & (INTR_STI | INTR_MOVSS));
    e->nmi.pending = (uint8_t)v->nmi_pending;
    e->nmi.masked = (v->intr_state & INTR_NMI) != 0;
    e->flags = KVM_VCPUEVENT_VALID_NMI_PENDING | KVM_VCPUEVENT_VALID_SHADOW;
}

static long set_events(struct kvm_vcpu *v, const struct kvm_vcpu_events *e)
{
    if (e->flags & ~(uint32_t)(KVM_VCPUEVENT_VALID_NMI_PENDING | KVM_VCPUEVENT_VALID_SIPI_VECTOR |
                               KVM_VCPUEVENT_VALID_SHADOW | KVM_VCPUEVENT_VALID_SMM))
        return -EINVAL;
    if ((e->flags & KVM_VCPUEVENT_VALID_SMM) && (e->smi.smm || e->smi.pending))
        return -EINVAL;                 /* (no SMM) */
    v->reinject_info = 0;
    v->exc_pending = 0;
    if (e->exception.injected || e->exception.pending) {
        if (e->exception.nr > 31)
            return -EINVAL;
        v->reinject_info = INTR_VALID | INTR_T_HWEXC | e->exception.nr | (e->exception.has_error_code ? INTR_ERRCODE : 0);
        v->reinject_err = e->exception.error_code;
        v->reinject_len = 0;
    } else if (e->interrupt.injected) {
        v->reinject_info = INTR_VALID | (e->interrupt.soft ? INTR_T_SWINT : INTR_T_EXT) | e->interrupt.nr;
        v->reinject_len = 0;
    } else if (e->nmi.injected) {
        v->reinject_info = INTR_VALID | INTR_T_NMI | 2;
    }
    if (e->flags & KVM_VCPUEVENT_VALID_NMI_PENDING)
        v->nmi_pending = e->nmi.pending != 0;
    v->intr_state &= ~INTR_NMI;
    if (e->nmi.masked)
        v->intr_state |= INTR_NMI;
    if (e->flags & KVM_VCPUEVENT_VALID_SHADOW)
        v->intr_state = (v->intr_state & ~(INTR_STI | INTR_MOVSS)) | (e->interrupt.shadow & 3u);
    return 0;
}

/* ---- the VM, its vCPUs, the files ---- */

static void vm_put(struct kvm_vm *vm)
{
    if (--vm->refs > 0)
        return;
    ept_clear(vm, P2V(vm->ept_root), 3, 0, 0, ~0ull, 1);
    frame_free(vm->ept_root);
    for (int c = 0; c < MAXCPU; c++)
        ept_all_stale[c] = 1;           /* (its EPTP's translations may linger on any CPU) */
    for (int i = 0; i < KVM_IOEVENTFDS; i++)
        if (vm->ioev[i].used)
            file_close(vm->ioev[i].ev);
    kvm_irqfd_release(vm);
    frame_free(vm->cring);              /* (each vCPU's mmap held its own reference) */
    mm_drop(vm->mm);
    kfree(vm);
}

static void vcpu_free(struct kvm_vcpu *v)
{
    if (v->vmcs)
        frame_free(v->vmcs);
    if (v->fpu_raw)
        kfree(v->fpu_raw);
    if (v->runip)
        inode_drop(v->runip);
    kfree(v);
}

static void vcpu_reset(struct kvm_vcpu *v)
{
    struct kvm_sregs *s = &v->sregs;
    memset(s, 0, sizeof *s);
    struct kvm_segment d = { .base = 0, .limit = 0xFFFF, .selector = 0, .type = 3, .present = 1, .s = 1 };
    s->ds = s->es = s->fs = s->gs = s->ss = d;
    s->cs = d;
    s->cs.type = 11;
    s->cs.selector = 0xF000;
    s->cs.base = 0xFFFF0000;
    s->tr = d;
    s->tr.type = 11;
    s->tr.s = 0;
    s->ldt = d;
    s->ldt.type = 2;
    s->ldt.s = 0;
    s->gdt.limit = s->idt.limit = 0xFFFF;
    s->cr0 = 0x60000010;
    v->rip = 0xFFF0;
    v->rflags = 2;
    uint32_t r[4];
    cpuid(1, 0, r);
    v->g.rdx = r[0];
    v->pat = 0x0007040600070406ull;
    v->apic_base = 0xFEE00000ull | 0x800 | (v->id == 0 ? 0x100 : 0);
    v->misc_enable = 1;
    v->xcr0 = 1;
    v->dr6 = 0xFFFF0FF0;
    v->dr7 = 0x400;
    v->mtrr_def = 0;
    memcpy(v->fpu, fpu_clean, fpu_size);
}

static long create_vcpu(struct kvm_vm *vm, uint64_t id)
{
    if (id >= KVM_VCPUS)
        return -EINVAL;
    id = array_index_nospec(id, KVM_VCPUS);     /* (0163) */
    if (vm->vcpu[id])
        return -EEXIST;
    struct kvm_vcpu *v = kmalloc(sizeof *v);
    if (!v)
        return -ENOMEM;
    memset(v, 0, sizeof *v);
    v->id = (int)id;
    v->cpu = -1;
    v->seen_cpu = -1;
    v->fresh = 1;
    v->fpu_raw = kmalloc(fpu_size + 64);
    v->vmcs = frame_alloc();
    v->runip = fs_anon_file(0600, "kvm-vcpu");
    uint64_t pa0 = 0, pa1 = 0;
    if (!v->fpu_raw || !v->vmcs || !v->runip) {
        if (v->runip)
            inode_hold(v->runip);
        vcpu_free(v);
        return -ENOMEM;
    }
    inode_hold(v->runip);
    v->runip->size = KVM_RUN_PAGES * PAGE_SIZE;
    if (fs_page(v->runip, 0, &pa0, 1) < 0 || fs_page(v->runip, 1, &pa1, 1) < 0 || !pa0 || !pa1) {
        vcpu_free(v);
        return -ENOMEM;
    }
    if (fs_ensure_pages(v->runip, 3) < 0) {
        vcpu_free(v);
        return -ENOMEM;
    }
    frame_ref(vm->cring);               /* page 2: the VM's ring, the same in every vCPU's mmap */
    v->runip->pages[2] = vm->cring;
    v->runip->seals = F_SEAL_SEAL | F_SEAL_GROW | F_SEAL_SHRINK;
    v->run = P2V(pa0);
    v->pio = P2V(pa1);
    memset(v->run, 0, PAGE_SIZE);
    v->fpu = (uint8_t *)(((uint64_t)(unsigned long)v->fpu_raw + 63) & ~63ull);
    *(uint32_t *)P2V(v->vmcs) = vmx.revision;
    if (vmx_cpu_on() < 0 || vmclear(v->vmcs) < 0) {
        vcpu_free(v);
        return -EIO;
    }
    vcpu_reset(v);
    lapic_reset(v);
    struct file *f = file_new(FILE_KVM_VCPU, O_RDWR);
    if (!f) {
        vcpu_free(v);
        return -ENOMEM;
    }
    v->vm = vm;
    vm->refs++;
    vm->vcpu[id] = v;
    if (vm->nvcpu <= (int)id)
        vm->nvcpu = (int)id + 1;
    f->priv = v;
    int fd = fd_install(f, 0, 1);
    if (fd < 0)
        file_close(f);
    return fd;
}

static long create_vm(uint64_t type)
{
    if (type != 0)
        return -EINVAL;
    if (!vmx.ok)
        return -EOPNOTSUPP;
    struct kvm_vm *vm = kmalloc(sizeof *vm);
    if (!vm)
        return -ENOMEM;
    memset(vm, 0, sizeof *vm);
    vm->ept_root = frame_alloc();
    vm->cring = frame_alloc();
    vm->mm = mm_hold(current);
    if (!vm->ept_root || !vm->cring || !vm->mm) {
        if (vm->ept_root)
            frame_free(vm->ept_root);
        if (vm->cring)
            frame_free(vm->cring);
        if (vm->mm)
            mm_drop(vm->mm);
        kfree(vm);
        return -ENOMEM;
    }
    memset(P2V(vm->cring), 0, PAGE_SIZE);
    vm->eptp = vm->ept_root | 6 | (3 << 3);    /* write-back, a walk of 4 */
    vm->refs = 1;
    struct file *f = file_new(FILE_KVM_VM, O_RDWR);
    if (!f) {
        vm_put(vm);
        return -ENOMEM;
    }
    f->priv = vm;
    int fd = fd_install(f, 0, 1);
    if (fd < 0)
        file_close(f);
    return fd;
}

/* ---- ioctls ---- */

#define KIO(nr)        (0xAE00u | (nr))
#define KIOW(nr, sz)   (0x40000000u | ((uint32_t)(sz) << 16) | 0xAE00u | (nr))
#define KIOR(nr, sz)   (0x80000000u | ((uint32_t)(sz) << 16) | 0xAE00u | (nr))
#define KIOWR(nr, sz)  (0xC0000000u | ((uint32_t)(sz) << 16) | 0xAE00u | (nr))

#define KVM_GET_API_VERSION         KIO(0x00)
#define KVM_CREATE_VM               KIO(0x01)
#define KVM_GET_MSR_INDEX_LIST      KIOWR(0x02, 4)
#define KVM_CHECK_EXTENSION         KIO(0x03)
#define KVM_GET_VCPU_MMAP_SIZE      KIO(0x04)
#define KVM_GET_SUPPORTED_CPUID     KIOWR(0x05, 8)
#define KVM_GET_EMULATED_CPUID      KIOWR(0x09, 8)
#define KVM_GET_MSR_FEATURE_INDEX_LIST KIOWR(0x0a, 4)
#define KVM_CREATE_VCPU             KIO(0x41)
#define KVM_GET_DIRTY_LOG           KIOW(0x42, 16)
#define KVM_SET_NR_MMU_PAGES        KIO(0x44)
#define KVM_GET_NR_MMU_PAGES        KIO(0x45)
#define KVM_SET_USER_MEMORY_REGION  KIOW(0x46, 32)
#define KVM_SET_TSS_ADDR            KIO(0x47)
#define KVM_SET_IDENTITY_MAP_ADDR   KIOW(0x48, 8)
#define KVM_IOEVENTFD               KIOW(0x79, 64)
#define KVM_RUN                     KIO(0x80)
#define KVM_GET_REGS                KIOR(0x81, sizeof(struct kvm_regs))
#define KVM_SET_REGS                KIOW(0x82, sizeof(struct kvm_regs))
#define KVM_GET_SREGS               KIOR(0x83, sizeof(struct kvm_sregs))
#define KVM_SET_SREGS               KIOW(0x84, sizeof(struct kvm_sregs))
#define KVM_INTERRUPT               KIOW(0x86, 4)
#define KVM_GET_MSRS                KIOWR(0x88, 8)
#define KVM_SET_MSRS                KIOW(0x89, 8)
#define KVM_SET_SIGNAL_MASK         KIOW(0x8b, 4)
#define KVM_GET_FPU                 KIOR(0x8c, sizeof(struct kvm_fpu))
#define KVM_SET_FPU                 KIOW(0x8d, sizeof(struct kvm_fpu))
#define KVM_SET_CPUID2              KIOW(0x90, 8)
#define KVM_GET_CPUID2              KIOWR(0x91, 8)
#define KVM_GET_MP_STATE            KIOR(0x98, 4)
#define KVM_SET_MP_STATE            KIOW(0x99, 4)
#define KVM_NMI                     KIO(0x9a)
#define KVM_GET_VCPU_EVENTS         KIOR(0x9f, sizeof(struct kvm_vcpu_events))
#define KVM_SET_VCPU_EVENTS         KIOW(0xa0, sizeof(struct kvm_vcpu_events))
#define KVM_GET_DEBUGREGS           KIOR(0xa1, sizeof(struct kvm_debugregs))
#define KVM_SET_DEBUGREGS           KIOW(0xa2, sizeof(struct kvm_debugregs))
#define KVM_ENABLE_CAP              KIOW(0xa3, 104)
#define KVM_SET_GSI_ROUTING         KIOW(0x6a, 8)
#define KVM_IRQFD                   KIOW(0x76, 32)
#define KVM_SET_CLOCK               KIOW(0x7b, sizeof(struct kvm_clock_data))
#define KVM_GET_CLOCK               KIOR(0x7c, sizeof(struct kvm_clock_data))
#define KVM_SIGNAL_MSI              KIOW(0xa5, 32)
#define KVM_CREATE_IRQCHIP          KIO(0x60)
#define KVM_IRQ_LINE                KIOW(0x61, 8)
#define KVM_TPR_ACCESS_REPORTING    KIOWR(0x92, 40)
#define KVM_SET_VAPIC_ADDR          KIOW(0x93, 8)
#define KVM_GET_LAPIC               KIOR(0x8e, 1024)
#define KVM_SET_LAPIC               KIOW(0x8f, 1024)
#define KVM_X86_SETUP_MCE           KIOW(0x9c, 8)
#define KVM_X86_GET_MCE_CAP_SUPPORTED KIOR(0x9d, 8)
#define KVM_X86_SET_MCE             KIOW(0x9e, 64)

struct kvm_clock_data {
    uint64_t clock;
    uint32_t flags, pad0;
    uint64_t realtime, host_tsc;
    uint32_t pad[4];
};
#define KVM_GET_XSAVE               KIOR(0xa4, 4096)
#define KVM_SET_XSAVE               KIOW(0xa5, 4096)
#define KVM_GET_XCRS                KIOR(0xa6, sizeof(struct kvm_xcrs))
#define KVM_SET_XCRS                KIOW(0xa7, sizeof(struct kvm_xcrs))

#define KVM_REGISTER_COALESCED_MMIO   KIOW(0x67, 16)
#define KVM_UNREGISTER_COALESCED_MMIO KIOW(0x68, 16)

/* ---- coalesced MMIO (KVM_CAP_COALESCED_MMIO): writes into a zone the
   VMM names (QEMU: the VGA window, a framebuffer) go into a ring the VMM
   empties at its next exit, instead of an exit each. A full ring: an exit
   as before. Reads exit as before (the VMM empties the ring first). All
   under the big lock: one writer at a time. ---- */
struct kvm_cmmio { uint64_t phys_addr; uint32_t len, pio; uint8_t data[8]; };
#define CRING_MAX ((PAGE_SIZE - 8) / sizeof(struct kvm_cmmio))

static long coalesced_zone(struct kvm_vm *vm, unsigned long arg, int add)
{
    struct { uint64_t addr; uint32_t size, pio; } z;
    if (copy_from_user(&z, arg, sizeof z))
        return -EFAULT;
    if (z.pio)
        return -EINVAL;                 /* (KVM_CAP_COALESCED_PIO: not here) */
    if (!add) {                         /* (as Linux: the zones inside the range go) */
        for (int i = 0; i < KVM_CZONES; i++)
            if (vm->czone[i].size && vm->czone[i].addr >= z.addr &&
                vm->czone[i].addr + vm->czone[i].size <= z.addr + z.size)
                vm->czone[i].size = 0;
        return 0;
    }
    if (!z.size || z.addr + z.size < z.addr)
        return -EINVAL;
    for (int i = 0; i < KVM_CZONES; i++)
        if (!vm->czone[i].size) {
            vm->czone[i].addr = z.addr;
            vm->czone[i].size = z.size;
            return 0;
        }
    return -ENOSPC;
}

/* a write of len bytes at gpa into the ring, if a zone holds it and there is room: 1 */
static int coalesced_write(struct kvm_vm *vm, uint64_t gpa, int len, uint64_t data)
{
    int in = 0;
    for (int i = 0; i < KVM_CZONES && !in; i++)
        in = vm->czone[i].size && gpa >= vm->czone[i].addr &&
             gpa + (uint64_t)len <= vm->czone[i].addr + vm->czone[i].size;
    if (!in)
        return 0;
    volatile uint32_t *hdr = P2V(vm->cring);           /* first (the VMM's), last (ours) */
    uint32_t first = __atomic_load_n(&hdr[0], __ATOMIC_ACQUIRE), last = hdr[1];
    if (first >= CRING_MAX || last >= CRING_MAX || (last + 1) % CRING_MAX == first)
        return 0;                       /* full (or the VMM wrote nonsense): an exit */
    struct kvm_cmmio *e = (struct kvm_cmmio *)((uint8_t *)P2V(vm->cring) + 8) + last;
    e->phys_addr = gpa;
    e->len = (uint32_t)len;
    e->pio = 0;
    memcpy(e->data, &data, 8);
    __atomic_store_n(&hdr[1], (uint32_t)((last + 1) % CRING_MAX), __ATOMIC_RELEASE);
    return 1;
}

/* the capabilities (KVM_CHECK_EXTENSION) */
static long check_extension(uint64_t cap)
{
    switch (cap) {
    case 3:   /* KVM_CAP_USER_MEMORY */
    case 4:   /* SET_TSS_ADDR */
    case 7:   /* EXT_CPUID */
    case 14:  /* MP_STATE */
    case 21:  /* DESTROY_MEMORY_REGION_WORKS */
    case 22:  /* USER_NMI */
    case 30:  /* JOIN_MEMORY_REGIONS_WORKS */
    case 36:  /* IOEVENTFD */
    case 37:  /* SET_IDENTITY_MAP_ADDR */
    case 40:  /* INTERNAL_ERROR_DATA */
    case 41:  /* VCPU_EVENTS */
    case 50:  /* DEBUGREGS */
    case 81:  /* READONLY_MEM */
    case 100: /* IOEVENTFD_NO_LENGTH (length 0: any access there) */
    case 122: /* IOEVENTFD_ANY_LENGTH (1, 2, 4, 8 and 0) */
    case 136: /* IMMEDIATE_EXIT */
    case 51:  /* X86_ROBUST_SINGLESTEP */
    case 39:  /* ADJUST_CLOCK: KVM_GET_CLOCK, KVM_SET_CLOCK (the VM's clock, kvmclock's) */
        return 1;
    case 31:  /* MCE: the banks a guest may have (its MSRs kept here, nothing ever raised) */
        return KVM_MCE_BANKS;
    case 25:  /* IRQ_ROUTING: how many GSIs (MSI routes) */
        return KVM_GSIS;
    case 0:   /* IRQCHIP: KVM_CREATE_IRQCHIP, the PIC, IOAPIC and APICs here (kvm_irqchip.c) */
    case 121: /* SPLIT_IRQCHIP: local APICs here, IOAPIC and PIC in the VMM (kvm_lapic.c) */
    case 26:  /* IRQ_INJECT_STATUS: KVM_IRQ_LINE_STATUS */
    case 33:  /* PIT2: KVM_CREATE_PIT2 */
    case 35:  /* PIT_STATE2: KVM_GET/SET_PIT2 */
    case 32:  /* IRQFD */
    case 77:  /* SIGNAL_MSI */
        return 1;
    case 55:  /* XSAVE (its area fits KVM_GET_XSAVE's 4096 bytes; without XSAVE, FXSAVE's in its layout, as Linux's) */
        return fpu_size <= 4096;
    case 56:  /* XCRS */
        return fpu_xfeatures != 0;
    case 9:   /* NR_VCPUS */
    case 66:  /* MAX_VCPUS */
    case 128: /* MAX_VCPU_ID */
        return KVM_VCPUS;
    case 10:  /* NR_MEMSLOTS */
        return KVM_SLOTS;
    case 15:  /* COALESCED_MMIO: the ring's page in the vCPU's mmap */
        return 2;
    }
    return 0;
}

static long sys_ioctl_kvm(uint64_t req, unsigned long arg)
{
    switch (req) {
    case KVM_GET_API_VERSION:
        return 12;
    case KVM_CREATE_VM:
        vmx_probe();
        return create_vm(arg);
    case KVM_CHECK_EXTENSION:
        vmx_probe();
        return vmx.ok ? check_extension(arg) : 0;
    case KVM_GET_VCPU_MMAP_SIZE:
        return KVM_RUN_PAGES * PAGE_SIZE;
    case KVM_GET_MSR_INDEX_LIST:
        return msr_index_list(arg);
    case KVM_GET_SUPPORTED_CPUID:
        vmx_probe();
        return vmx.ok ? get_supported_cpuid(arg) : -EOPNOTSUPP;
    case KVM_X86_GET_MCE_CAP_SUPPORTED: {
        uint64_t cap = MCG_CTL_P | KVM_MCE_BANKS;
        return copy_to_user(arg, &cap, 8) ? -EFAULT : 0;
    }
    case KVM_GET_EMULATED_CPUID: {
        struct kvm_cpuid2_hdr h = { 0, 0 };
        return copy_to_user(arg, &h, sizeof h) ? -EFAULT : 0;
    }
    }
    return -EINVAL;
}

static long vm_ioctl(struct kvm_vm *vm, uint64_t req, unsigned long arg)
{
    if (current->mm != vm->mm)
        return -EIO;                    /* (a VM is its VMM's: Linux's answer to another) */
    switch (req) {
    case KVM_CREATE_VCPU:
        return create_vcpu(vm, arg);
    case KVM_SET_USER_MEMORY_REGION:
        return set_memory(vm, arg);
    case KVM_SET_TSS_ADDR:
        vm->tss_addr = arg;             /* (unrestricted guest: no real-mode TSS needed) */
        return 0;
    case KVM_SET_IDENTITY_MAP_ADDR: {
        uint64_t a;
        if (copy_from_user(&a, arg, 8))
            return -EFAULT;
        vm->identity_addr = a;
        return 0;
    }
    case KVM_SET_NR_MMU_PAGES:
        return 0;
    case KVM_GET_NR_MMU_PAGES:
        return 0;
    case KVM_IOEVENTFD:
        return set_ioeventfd(vm, arg);
    case KVM_REGISTER_COALESCED_MMIO:
        return coalesced_zone(vm, arg, 1);
    case KVM_UNREGISTER_COALESCED_MMIO:
        return coalesced_zone(vm, arg, 0);
    case KVM_CHECK_EXTENSION:
        return check_extension(arg);
    case KVM_GET_DIRTY_LOG: {
        struct { uint32_t slot, pad; uint64_t bitmap; } d;
        if (copy_from_user(&d, arg, sizeof d))
            return -EFAULT;
        if (d.slot >= KVM_SLOTS)
            return -ENOENT;
        d.slot = (uint32_t)array_index_nospec(d.slot, KVM_SLOTS);  /* (0163) */
        if (!vm->slot[d.slot].used || !(vm->slot[d.slot].flags & KVM_MEM_LOG_DIRTY_PAGES))
            return -ENOENT;
        uint64_t pages = vm->slot[d.slot].size / PAGE_SIZE, words = (pages + 63) / 64;
        for (uint64_t w = 0; w < words; w++) {
            uint64_t bits = w + 1 < words || !(pages % 64) ? ~0ull : (1ull << (pages % 64)) - 1;
            if (copy_to_user(d.bitmap + 8 * w, &bits, 8))
                return -EFAULT;
        }
        return 0;
    }
    case KVM_SET_GSI_ROUTING:
        return kvm_set_gsi_routing(vm, arg);
    case KVM_IRQFD:
        return kvm_irqfd(vm, arg);
    case KVM_SIGNAL_MSI: {
        struct { uint32_t address_lo, address_hi, data, flags, devid; uint8_t pad[12]; } m;
        if (copy_from_user(&m, arg, sizeof m))
            return -EFAULT;
        if (!vm->kapic)
            return -ENXIO;
        if (m.flags || m.address_hi)
            return -EINVAL;
        return lapic_msi(vm, m.address_lo, m.data);
    }
    case KVM_IRQ_LINE: {                /* a GSI raised or lowered, through its routes */
        uint32_t l[2];
        if (copy_from_user(l, arg, 8))
            return -EFAULT;
        if (!vm->kapic)
            return -ENXIO;
        if (l[0] >= KVM_GSIS)
            return -EINVAL;
        kvm_set_gsi(vm, l[0], l[1] != 0);
        return 0;
    }
    case KVM_CREATE_IRQCHIP:            /* PIC, IOAPIC (and each vCPU's APIC): before any vCPU, as Linux */
        if (vm->kapic)
            return -EEXIST;
        if (vm->nvcpu)
            return -EINVAL;
        irqchip_create(vm);
        return 0;
    case KVM_GET_CLOCK: {
        struct kvm_clock_data c;
        memset(&c, 0, sizeof c);
        c.clock = clock_ns() + vm->clock_off;
        return copy_to_user(arg, &c, sizeof c) ? -EFAULT : 0;
    }
    case KVM_SET_CLOCK: {
        struct kvm_clock_data c;
        if (copy_from_user(&c, arg, sizeof c))
            return -EFAULT;
        if (c.flags & ~2u)              /* (KVM_CLOCK_REALTIME: not here) */
            return -EINVAL;
        vm->clock_off = c.clock - clock_ns();
        for (int i = 0; i < vm->nvcpu; i++)
            if (vm->vcpu[i])
                vm->vcpu[i]->pvclock_dirty = 1;
        return 0;
    }
    case KVM_ENABLE_CAP: {
        struct { uint32_t cap, flags; uint64_t args[4]; uint8_t pad[64]; } c;
        if (copy_from_user(&c, arg, sizeof c))
            return -EFAULT;
        if (c.cap == 121 && !c.flags) { /* KVM_CAP_SPLIT_IRQCHIP: before any vCPU, as Linux's */
            if (vm->nvcpu || vm->kapic || c.args[0] > 256)
                return -EINVAL;
            vm->kapic = 1;
            return 0;
        }
        return -EINVAL;
    }
    }
    return irqchip_ioctl(vm, req, arg);  /* (the PIC's, IOAPIC's and PIT's; else -ENOTTY) */
}

static long vcpu_ioctl(struct kvm_vcpu *v, uint64_t req, unsigned long arg)
{
    if (current->mm != v->vm->mm)
        return -EIO;
    if (v->busy)
        return -EBUSY;                  /* (another thread in its KVM_RUN) */
    switch (req) {
    case KVM_RUN: {
        if (arg)
            return -EINVAL;
        v->busy = 1;
        long r = vcpu_run(v);
        v->busy = 0;
        return r;
    }
    case KVM_GET_REGS: {
        struct kvm_regs r;
        get_regs(v, &r);
        return copy_to_user(arg, &r, sizeof r) ? -EFAULT : 0;
    }
    case KVM_SET_REGS: {
        struct kvm_regs r;
        if (copy_from_user(&r, arg, sizeof r))
            return -EFAULT;
        set_regs(v, &r);
        return 0;
    }
    case KVM_GET_SREGS: {
        struct kvm_sregs s;
        get_sregs(v, &s);
        return copy_to_user(arg, &s, sizeof s) ? -EFAULT : 0;
    }
    case KVM_SET_SREGS: {
        struct kvm_sregs s;
        if (copy_from_user(&s, arg, sizeof s))
            return -EFAULT;
        return set_sregs(v, &s);
    }
    case KVM_INTERRUPT: {
        uint32_t irq;
        if (copy_from_user(&irq, arg, 4))
            return -EFAULT;
        if (irq > 255)
            return -EINVAL;
        if (v->vm->full)
            return -ENXIO;              /* (the PIC is here: KVM_IRQ_LINE) */
        if (v->irq_pending)
            return -EEXIST;
        v->irq_pending = 1;
        v->irq_vector = (int)irq;
        return 0;
    }
    case KVM_NMI:
        v->nmi_pending = 1;
        return 0;
    case KVM_GET_MSRS:
        return msrs_io(v, arg, 0);
    case KVM_SET_MSRS:
        return msrs_io(v, arg, 1);
    case KVM_SET_CPUID2:
        return set_cpuid2(v, arg);
    case KVM_GET_CPUID2:
        return get_cpuid2(v, arg);
    case KVM_GET_FPU: {
        struct kvm_fpu f;
        get_fpu(v, &f);
        return copy_to_user(arg, &f, sizeof f) ? -EFAULT : 0;
    }
    case KVM_SET_FPU: {
        struct kvm_fpu f;
        if (copy_from_user(&f, arg, sizeof f))
            return -EFAULT;
        set_fpu(v, &f);
        return 0;
    }
    case KVM_GET_XSAVE: {
        if (fpu_size > 4096)
            return -EINVAL;
        /* (a buffer per call, never a static one: the copy may sleep, and another
           VM's registers be put in it meanwhile: 0163) */
        uint8_t *buf = kzalloc(4096);
        if (!buf)
            return -ENOMEM;
        memcpy(buf, v->fpu, fpu_size);
        if (!fpu_xfeatures)
            buf[512] = 3;               /* (FXSAVE's: x87 and SSE in XSTATE_BV) */
        long e = copy_to_user(arg, buf, 4096) ? -EFAULT : 0;
        kfree(buf);
        return e;
    }
    case KVM_SET_XSAVE: {
        if (fpu_size > 4096)
            return -EINVAL;
        uint8_t *raw = kmalloc(4096 + 64);      /* (per call: 0163) */
        if (!raw)
            return -ENOMEM;
        uint8_t *buf = (uint8_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
        long e = 0;
        if (copy_from_user(buf, arg, 4096)) {
            e = -EFAULT;
        } else {
            fpu_sanitize(buf);          /* (as a signal frame's: never a faulting XRSTOR) */
            memcpy(v->fpu, buf, fpu_size);
        }
        kfree(raw);
        return e;
    }
    case KVM_GET_XCRS: {
        struct kvm_xcrs x;
        memset(&x, 0, sizeof x);
        x.nr_xcrs = 1;
        x.xcrs[0].xcr = 0;
        x.xcrs[0].value = v->xcr0;
        return copy_to_user(arg, &x, sizeof x) ? -EFAULT : 0;
    }
    case KVM_SET_XCRS: {
        struct kvm_xcrs x;
        if (copy_from_user(&x, arg, sizeof x))
            return -EFAULT;
        if (x.nr_xcrs > 16)
            return -EINVAL;
        for (uint32_t i = 0; i < x.nr_xcrs; i++) {
            uint64_t val = x.xcrs[i].value;
            if (x.xcrs[i].xcr != 0 || !(val & 1) || (val & ~fpu_xfeatures) || ((val & 4) && !(val & 2)))
                return -EINVAL;
            v->xcr0 = val;
        }
        return 0;
    }
    case KVM_GET_MP_STATE: {
        uint32_t s = (uint32_t)v->mp_state;     /* KVM_MP_STATE_RUNNABLE, _UNINITIALIZED, _INIT_RECEIVED, _HALTED */
        return copy_to_user(arg, &s, 4) ? -EFAULT : 0;
    }
    case KVM_SET_MP_STATE: {
        uint32_t s;
        if (copy_from_user(&s, arg, 4))
            return -EFAULT;
        if (s > 4 || (!v->vm->kapic && s != 0 && s != 3))
            return -EINVAL;             /* (waiting for INIT/SIPI: an APIC here only) */
        v->mp_state = s == 4 ? 2 : (int)s;      /* (SIPI_RECEIVED: as INIT_RECEIVED, the SIPI to come again) */
        if (!v->vm->kapic && s == 3)
            v->mp_state = 0;            /* (no APIC here: the VMM keeps the halt) */
        return 0;
    }
    case KVM_GET_VCPU_EVENTS: {
        struct kvm_vcpu_events e;
        get_events(v, &e);
        return copy_to_user(arg, &e, sizeof e) ? -EFAULT : 0;
    }
    case KVM_SET_VCPU_EVENTS: {
        struct kvm_vcpu_events e;
        if (copy_from_user(&e, arg, sizeof e))
            return -EFAULT;
        return set_events(v, &e);
    }
    case KVM_GET_DEBUGREGS: {
        struct kvm_debugregs d;
        memset(&d, 0, sizeof d);
        memcpy(d.db, v->dr, sizeof d.db);
        d.dr6 = v->dr6 | 0xFFFF0FF0ull;
        d.dr7 = v->dr7 | 0x400;
        return copy_to_user(arg, &d, sizeof d) ? -EFAULT : 0;
    }
    case KVM_SET_DEBUGREGS: {
        struct kvm_debugregs d;
        if (copy_from_user(&d, arg, sizeof d))
            return -EFAULT;
        if (d.flags || (d.dr6 >> 32) || (d.dr7 >> 32))
            return -EINVAL;
        memcpy(v->dr, d.db, sizeof d.db);
        v->dr6 = d.dr6;
        v->dr7 = d.dr7;
        return 0;
    }
    case KVM_X86_SETUP_MCE: {
        uint64_t cap;
        if (copy_from_user(&cap, arg, 8))
            return -EFAULT;
        uint64_t banks = cap & 0xFF;
        if (!banks || banks > KVM_MCE_BANKS || (cap & ~(uint64_t)(MCG_CTL_P | 0xFF)))
            return -EINVAL;
        v->mcg_cap = cap;
        v->mcg_ctl = (cap & MCG_CTL_P) ? ~0ull : 0;
        for (uint64_t b = 0; b < banks; b++)
            v->mce[b][0] = ~0ull;
        return 0;
    }
    case KVM_GET_LAPIC:
        if (!v->vm->kapic)
            return -ENXIO;
        {
            uint8_t *page = kmalloc(1024);      /* (per call: 0163) */
            if (!page)
                return -ENOMEM;
            memcpy(page, v->apic, 1024);
            uint32_t cc;
            lapic_read(v, 0x390, &cc);
            memcpy(page + 0x390, &cc, 4);
            long e = copy_to_user(arg, page, 1024) ? -EFAULT : 0;
            kfree(page);
            return e;
        }
    case KVM_SET_LAPIC: {
        if (!v->vm->kapic)
            return -ENXIO;
        uint8_t *page = kmalloc(1024);  /* (per call: 0163) */
        if (!page)
            return -ENOMEM;
        if (copy_from_user(page, arg, 1024)) {
            kfree(page);
            return -EFAULT;
        }
        memcpy(v->apic, page, 1024);
        uint32_t tmict;
        memcpy(&tmict, page + 0x380, 4);
        kfree(page);
        lapic_write(v, 0x380, tmict);   /* (the timer started again from its initial count) */
        return 0;
    }
    case KVM_TPR_ACCESS_REPORTING:     /* QEMU's kvmvapic (old Windows' TPR patching) asks it: taken, */
    case KVM_SET_VAPIC_ADDR:            /* but no TPR access is ever reported, so its patching never starts
                                           and the vapic page is never used */
        return v->vm->kapic ? 0 : -ENXIO;
    case KVM_X86_SET_MCE:
        return -EINVAL;                 /* (no machine checks raised in guests) */
    case KVM_SET_SIGNAL_MASK:
        return -EINVAL;                 /* (KVM_CAP_IMMEDIATE_EXIT's way instead) */
    case KVM_ENABLE_CAP:
        return -EINVAL;
    }
    return -ENOTTY;
}

int kvm_open(struct file **out, int flags)
{
    struct file *f = file_new(FILE_KVM, flags);
    if (!f)
        return -ENOMEM;
    *out = f;
    return 0;
}

long kvm_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    long r = -ENOTTY;
    if (f->kind == FILE_KVM)
        r = sys_ioctl_kvm(req, arg);
    else if (f->kind == FILE_KVM_VM)
        r = vm_ioctl(f->priv, req, arg);
    else if (f->kind == FILE_KVM_VCPU)
        r = vcpu_ioctl(f->priv, req, arg);
    static uint32_t told[16];
    if (r == -ENOTTY || (r == -EINVAL && f->kind == FILE_KVM)) {   /* (one an unknown VMM may want: said once) */
        int i, seen = 0;
        for (i = 0; i < 16 && told[i]; i++)
            if (told[i] == (uint32_t)req)
                seen = 1;
        if (!seen && i < 16) {
            told[i] = (uint32_t)req;
            kprintf("kvm: ioctl %#x (%d) not here\n", (unsigned)req, f->kind - FILE_KVM);
        }
    }
    return r;
}

void kvm_close(struct file *f)
{
    if (f->kind == FILE_KVM_VM && f->priv) {
        vm_put(f->priv);
    } else if (f->kind == FILE_KVM_VCPU && f->priv) {
        struct kvm_vcpu *v = f->priv;
        struct kvm_vm *vm = v->vm;
        vm->vcpu[v->id] = 0;
        vcpu_free(v);
        vm_put(vm);
    }
    f->priv = 0;
}

/* the vCPU's mmap: its kvm_run page, the port I/O page, the VM's coalesced MMIO ring */
struct inode *kvm_vcpu_pages(struct file *f, uint64_t off, uint64_t len)
{
    if (f->kind != FILE_KVM_VCPU || !f->priv || (off & (PAGE_SIZE - 1)) || off > KVM_RUN_PAGES * PAGE_SIZE ||
        len > KVM_RUN_PAGES * PAGE_SIZE - off)
        return 0;
    return ((struct kvm_vcpu *)f->priv)->runip;
}

void kvm_make_node(void)
{
    vmx_probe();
    if (!vmx.ok) {
        kprintf("kvm: no /dev/kvm (%s)\n", vmx.why ? vmx.why : "?");
        return;
    }
    /* root's only, as Linux's kernel makes it; udev's rule (static_node=kvm)
       gives it to group kvm, 0660 (0015: it was 0666, any user's) */
    fs_mknod(fs_ipath(mount_devroot()), "kvm", S_IFCHR | 0600, DEV_KVM);
}

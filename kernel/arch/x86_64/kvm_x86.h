/* Rainyday x86-64: /dev/kvm's insides, shared by kvm.c and kvm_emul.c
   (ticket 0166). The ABI's structures are Linux's (include/uapi/linux/kvm.h,
   arch/x86/include/uapi/asm/kvm.h): facts of the interface. */
#ifndef RAINYDAY_KVM_X86_H
#define RAINYDAY_KVM_X86_H
#include <stdint.h>

/* ---- the ABI ---- */

struct kvm_segment {
    uint64_t base;
    uint32_t limit;
    uint16_t selector;
    uint8_t type, present, dpl, db, s, l, g, avl, unusable, padding;
};

struct kvm_dtable {
    uint64_t base;
    uint16_t limit, padding[3];
};

struct kvm_sregs {
    struct kvm_segment cs, ds, es, fs, gs, ss, tr, ldt;
    struct kvm_dtable gdt, idt;
    uint64_t cr0, cr2, cr3, cr4, cr8, efer, apic_base;
    uint64_t interrupt_bitmap[4];
};

struct kvm_regs {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rsp, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, rflags;
};

struct kvm_fpu {
    uint8_t fpr[8][16];
    uint16_t fcw, fsw;
    uint8_t ftwx, pad1;
    uint16_t last_opcode;
    uint64_t last_ip, last_dp;
    uint8_t xmm[16][16];
    uint32_t mxcsr, pad2;
};

struct kvm_msr_entry {
    uint32_t index, reserved;
    uint64_t data;
};

struct kvm_cpuid_entry2 {
    uint32_t function, index, flags, eax, ebx, ecx, edx, padding[3];
};
#define KVM_CPUID_FLAG_SIGNIFCANT_INDEX 1

struct kvm_vcpu_events {
    struct { uint8_t injected, nr, has_error_code, pending; uint32_t error_code; } exception;
    struct { uint8_t injected, nr, soft, shadow; } interrupt;
    struct { uint8_t injected, pending, masked, pad; } nmi;
    uint32_t sipi_vector, flags;
    struct { uint8_t smm, pending, smm_inside_nmi, latched_init; } smi;
    struct { uint8_t pending; } triple_fault;
    uint8_t reserved[26];
    uint8_t exception_has_payload;
    uint64_t exception_payload;
};
#define KVM_VCPUEVENT_VALID_NMI_PENDING 1
#define KVM_VCPUEVENT_VALID_SIPI_VECTOR 2
#define KVM_VCPUEVENT_VALID_SHADOW      4
#define KVM_VCPUEVENT_VALID_SMM         8

struct kvm_debugregs {
    uint64_t db[4], dr6, dr7, flags, reserved[9];
};

struct kvm_xcr { uint32_t xcr, reserved; uint64_t value; };
struct kvm_xcrs {
    uint32_t nr_xcrs, flags;
    struct kvm_xcr xcrs[16];
    uint64_t padding[16];
};

struct kvm_userspace_memory_region {
    uint32_t slot, flags;
    uint64_t guest_phys_addr, memory_size, userspace_addr;
};
#define KVM_MEM_LOG_DIRTY_PAGES 1
#define KVM_MEM_READONLY        2

struct kvm_ioeventfd {
    uint64_t datamatch, addr;
    uint32_t len;
    int32_t fd;
    uint32_t flags;
    uint8_t pad[36];
};
#define KVM_IOEVENTFD_FLAG_DATAMATCH 1
#define KVM_IOEVENTFD_FLAG_PIO       2
#define KVM_IOEVENTFD_FLAG_DEASSIGN  4

/* kvm_run: the page the VMM maps from the vCPU's descriptor */
struct kvm_run {
    uint8_t request_interrupt_window, immediate_exit, padding1[6];
    uint32_t exit_reason;
    uint8_t ready_for_interrupt_injection, if_flag;
    uint16_t flags;
    uint64_t cr8, apic_base;
    union {
        struct { uint64_t hardware_exit_reason; } hw;
        struct { uint64_t hardware_entry_failure_reason; uint32_t cpu; } fail_entry;
        struct { uint32_t exception, error_code; } ex;
        struct { uint8_t direction, size; uint16_t port; uint32_t count; uint64_t data_offset; } io;
        struct { uint64_t phys_addr; uint8_t data[8]; uint32_t len; uint8_t is_write; } mmio;
        struct { uint32_t suberror, ndata; uint64_t data[16]; } internal;
        struct { uint32_t type, ndata; uint64_t data[16]; } system_event;
        struct { uint8_t vector; } eoi;
        char padding[256];
    };
    uint64_t kvm_valid_regs, kvm_dirty_regs;
    char s[2048];
};
#define KVM_EXIT_UNKNOWN          0
#define KVM_EXIT_EXCEPTION        1
#define KVM_EXIT_IO               2
#define KVM_EXIT_HLT              5
#define KVM_EXIT_MMIO             6
#define KVM_EXIT_IRQ_WINDOW_OPEN  7
#define KVM_EXIT_SHUTDOWN         8
#define KVM_EXIT_FAIL_ENTRY       9
#define KVM_EXIT_INTR             10
#define KVM_EXIT_INTERNAL_ERROR   17
#define KVM_EXIT_IOAPIC_EOI       26
#define KVM_INTERNAL_ERROR_EMULATION 1
#define KVM_INTERNAL_ERROR_SIMUL_EX  2
#define KVM_INTERNAL_ERROR_DELIVERY_EV 3
#define KVM_EXIT_IO_IN  0
#define KVM_EXIT_IO_OUT 1
#define KVM_RUN_PAGES   3               /* kvm_run, port I/O's data (KVM_PIO_PAGE_OFFSET 1), the VM's coalesced MMIO ring (2) */
#define KVM_CZONES      16              /* coalesced MMIO zones a VM may have */

/* ---- the insides ---- */

struct vmx_gprs {                       /* vmx_entry.S's layout */
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp, r8, r9, r10, r11, r12, r13, r14, r15, cr2;
};

#define KVM_SLOTS     32
#define KVM_VCPUS     16
#define KVM_IOEVENTFDS 64
#define KVM_CPUID_MAX 128
#define KVM_MCE_BANKS 32

struct kvm_slot {
    int used;
    uint32_t flags;
    uint64_t gpa, size, hva;
};

struct kvm_ioev {
    int used, pio;
    uint64_t addr, datamatch;
    uint32_t len;
    int match;
    struct file *ev;                    /* the eventfd, held */
};

struct kvm_vcpu;

#define KVM_GSIS     1024               /* GSIs (KVM_CAP_IRQ_ROUTING) */
#define KVM_ROUTES   1024               /* routing entries (a GSI may have several: PIC and IOAPIC) */
#define KVM_IRQFDS   64

struct kvm_route {
    uint32_t gsi;
    uint8_t type;                       /* 1 IRQCHIP, 2 MSI (KVM_IRQ_ROUTING_*) */
    uint8_t chip, pin;                  /* IRQCHIP: 0 PIC master, 1 PIC slave, 2 IOAPIC */
    uint32_t addr_lo, data;             /* MSI */
};

/* the in-kernel PIC, IOAPIC and PIT (kvm_irqchip.c; KVM_CREATE_IRQCHIP,
   KVM_CREATE_PIT2): their state as KVM's ABI has it */
struct kvm_pic_state {
    uint8_t last_irr, irr, imr, isr, priority_add, irq_base, read_reg_select, poll, special_mask, init_state,
            auto_eoi, rotate_on_auto_eoi, special_fully_nested_mode, init4, elcr, elcr_mask;
};

struct kvm_ioapic_state {
    uint64_t base_address;
    uint32_t ioregsel, id, irr, pad;
    uint64_t redirtbl[24];
};

struct kvm_pit_channel_state {
    uint32_t count;                     /* (65536 for 0) */
    uint16_t latched_count;
    uint8_t count_latched, status_latched, status, read_state, write_state, write_latch, rw_mode, mode, bcd, gate;
    int64_t count_load_time;            /* clock_ns */
};

struct kvm_pit_state2 {
    struct kvm_pit_channel_state channels[3];
    uint32_t flags;                     /* KVM_PIT_FLAGS_SPEAKER_DATA_ON 2 */
    uint32_t reserved[9];
};

struct kvm_irqfd_ent {
    int used;
    uint32_t gsi;
    struct file *ev;                    /* the eventfd, held, hooked */
    struct kvm_vm *vm;
};

struct kvm_vm {
    int refs;                           /* its file and each vCPU's */
    uint64_t cring;                     /* the coalesced MMIO ring's frame: page 2 of each vCPU's mmap */
    struct { uint64_t addr; uint32_t size; } czone[KVM_CZONES];     /* (size 0: unused) */
    struct mm *mm;                      /* the VMM's memory: slots are addresses in it */
    uint64_t eptp;                      /* EPT's root, with its type and walk length */
    uint64_t ept_root;                  /* (its frame) */
    uint64_t ept_gen;                   /* bumped when entries go: an INVEPT before the next entry */
    uint64_t mapped;                    /* EPT entries now (pinned frames) */
    struct kvm_slot slot[KVM_SLOTS];
    struct kvm_vcpu *vcpu[KVM_VCPUS];
    int nvcpu;
    struct kvm_ioev ioev[KVM_IOEVENTFDS];
    uint64_t tss_addr, identity_addr;
    int kapic;                          /* each vCPU's local APIC here (kvm_lapic.c): split or full */
    int full;                           /* KVM_CREATE_IRQCHIP: the PIC and IOAPIC here too (kvm_irqchip.c) */
    struct kvm_route route[KVM_ROUTES];
    int nroutes;
    struct kvm_pic_state pic[2];
    uint8_t pic_out;                    /* the master's INT line (ExtINT to vCPU 0) */
    struct kvm_ioapic_state ioapic;
    uint32_t ioapic_level;              /* each pin's line as last set */
    int pit_on;                         /* KVM_CREATE_PIT2 */
    struct kvm_pit_state2 pit;
    uint64_t pit_irq_due;               /* clock_ns of channel 0's next interrupt (0: none) */
    struct kvm_irqfd_ent irqfd[KVM_IRQFDS];
    int64_t clock_off;                  /* KVM_SET_CLOCK's: the VM's clock less the host's */
};

struct kvm_vcpu {
    struct kvm_vm *vm;
    int id;
    struct inode *runip;                /* its kvm_run pages (the VMM maps them) */
    struct kvm_run *run;
    uint8_t *pio;                       /* the second page: port I/O's data */
    uint64_t vmcs;                      /* its VMCS's frame */
    int cpu;                            /* the CPU its VMCS is current on, -1: none (cleared) */
    int launched;                       /* VMLAUNCHed since its last VMCLEAR */
    volatile int in_guest;              /* between entry and exit */
    uint64_t seen_gen;                  /* ept_gen of its last INVEPT, */
    int seen_cpu;                       /* on this CPU */
    int fresh;                          /* the VMCS needs its fixed fields (once, at the first load) */
    int loaded;                         /* the VMCS current on this CPU, the guest's FPU and MSRs in place */
    int busy;                           /* in KVM_RUN (another ioctl on it waits) */
    uint64_t h_star, h_lstar, h_cstar, h_fmask, h_kgsbase, h_tsc_aux;     /* the host's, while the guest's are in */
    uint16_t h_ds, h_es;
    struct vmx_gprs g;
    uint64_t rsp, rip, rflags;          /* (the VMCS's while loaded) */
    struct kvm_sregs sregs;             /* segments, CRs (cr0, cr4: as the guest sees them), EFER (the VMCS's is newer while loaded) */
    uint32_t intr_state;                /* interruptibility (STI, MOV SS, NMI blocking) */
    uint64_t pat;
    uint64_t star, lstar, cstar, fmask, kgsbase, tsc_aux;   /* switched by hand */
    uint64_t sysenter_cs, sysenter_esp, sysenter_eip;
    uint64_t apic_base, misc_enable, tsc_offset, spec_ctrl, mtrr_def, mtrr[24], mtrr_var[16];
    uint64_t dr[4], dr6, dr7;
    uint64_t mcg_cap, mcg_status, mcg_ctl, mce[KVM_MCE_BANKS][4];   /* KVM_X86_SETUP_MCE's banks: CTL, STATUS, ADDR, MISC */
    uint64_t xcr0;
    uint64_t cr8;                       /* the TPR (no APIC here: the VMM's) */
    uint64_t pdpte[4];                  /* PAE paging's, loaded at a CR0, CR4 change or KVM_SET_SREGS */
    uint8_t *fpu;                       /* the guest's XSAVE area (fpu_size, 64-aligned) */
    uint8_t *fpu_raw;
    /* events */
    int irq_pending, irq_vector;        /* KVM_INTERRUPT's, not yet injected */
    int nmi_pending;
    uint32_t reinject_info, reinject_err, reinject_len;     /* an event the last exit cut off */
    int exc_pending;                    /* an exception to inject (one of ours: #GP, #UD, #DB, #AC) */
    uint32_t exc_info, exc_err;
    uint64_t pvclock_msr, wall_msr;     /* kvmclock's MSRs (bit 0: on) */
    int pvclock_dirty;                  /* its page to be written again (the clock set) */
    volatile int blocked;               /* asleep in vcpu_wait (a wakeup on the vCPU to look again) */
    /* what the VMM is to complete at the next KVM_RUN */
    int io_in_pending;                  /* an IN: the value from the pio page into rax */
    int io_size, io_count, io_string, io_rep, io_df;
    uint64_t io_addr, io_mask;
    int slow;                           /* an exit to finish with the vCPU not loaded (kvm.c's SLOW_*) */
    uint64_t slow_qual, slow_gpa;
    uint32_t slow_info, slow_len;
    int x2_eoi;                         /* SLOW_X2EOI: a level vector's EOI by the x2APIC's MSR, + 1 */
    int mmio_read_pending;              /* an MMIO read: its value into the register */
    int mmio_reg, mmio_len, mmio_sext, mmio_dlen;
    uint64_t mmio_next_rip;
    /* CPUID */
    int ncpuid;
    struct kvm_cpuid_entry2 cpuid[KVM_CPUID_MAX];
    /* the local APIC (kvm_lapic.c; the VM's split irqchip) */
    uint8_t apic[1024];                 /* its registers, as KVM_GET_LAPIC's page */
    uint64_t timer_due, timer_period;   /* clock_ns of the next expiry (0: none), periodic's interval */
    uint64_t timer_start;               /* (clock_ns) the count started: the current count from it */
    int mp_state;                       /* KVM_MP_STATE_*: RUNNABLE, UNINITIALIZED, INIT_RECEIVED, HALTED */
    int sipi_pending, sipi_vector;
    uint64_t sigmask;
    int sigmask_set;
};

/* the guest's memory, as its VMM's (kvm.c) */
int kvm_read_gpa(struct kvm_vcpu *v, uint64_t gpa, void *buf, uint64_t n);
int kvm_write_gpa(struct kvm_vcpu *v, uint64_t gpa, const void *buf, uint64_t n);
uint64_t kvm_reg(struct kvm_vcpu *v, int r);           /* rax 0 .. r15 15, as the guest has them now */
void kvm_set_reg(struct kvm_vcpu *v, int r, uint64_t val);

/* (kvm_emul.c works on a vCPU not loaded: its state all in struct kvm_vcpu) */

/* kvm_emul.c: the guest's linear address la to a physical one (its page
   tables, as its CR0, CR4, EFER say); write: the access writes. 0, or -1:
   not mapped (a #PF the guest should see: not emulated here) */
int kvm_gva_to_gpa(struct kvm_vcpu *v, uint64_t la, int write, uint64_t *gpa);

/* kvm_emul.c: an MMIO access at gpa by the instruction at the guest's rip:
   decoded. The result says what it is: 0 not one this decoder takes; else
   the instruction's length; *is_write, *len (bytes), for a write *data;
   for a read *reg (0..15, or 16 + n: the low byte register AH..BH of n),
   *sext (sign- rather than zero-extended), *dlen (the destination's size) */
struct kvm_mmio_op {
    int is_write, len, reg, sext, dlen;
    uint64_t data;
    int str, rep, asz;          /* STOS, MOVS: one element a time (str 1 STOS, 2 MOVS) */
};
int kvm_decode_mmio(struct kvm_vcpu *v, struct kvm_mmio_op *op);
uint64_t kvm_mmio_after(struct kvm_vcpu *v, const struct kvm_mmio_op *op, int n);  /* the rip after a write (a string's registers moved) */
/* kvm_irqchip.c */
void irqchip_create(struct kvm_vm *vm);
int kvm_set_gsi(struct kvm_vm *vm, uint32_t gsi, int level);   /* >0 delivered, 0 not (masked, coalesced) */
int pic_port(struct kvm_vm *vm, int port, int in, uint32_t *val);  /* 1: the PIC's or the PIT's (done) */
int pic_pending(struct kvm_vm *vm);
int pic_ack(struct kvm_vm *vm);                 /* the vector, taken (IRR to ISR) */
int ioapic_mmio(struct kvm_vm *vm, uint64_t gpa, int write, uint32_t *val);   /* 1: the IOAPIC's */
void ioapic_eoi(struct kvm_vm *vm, int vector);
void pit_check(struct kvm_vm *vm, uint64_t now);
long irqchip_ioctl(struct kvm_vm *vm, uint64_t req, uint64_t arg);   /* -ENOTTY: not one of these */

/* kvm_lapic.c */
int lapic_irq(struct kvm_vm *vm, int logical, uint32_t dest, int mode, int vec, int trig);   /* an IOAPIC's: the count reached */
void lapic_reset(struct kvm_vcpu *v);
int lapic_read(struct kvm_vcpu *v, uint32_t off, uint32_t *val);
int lapic_write(struct kvm_vcpu *v, uint32_t off, uint32_t val);   /* >0: an EOI of a level vector (that vector + 1) */
int lapic_pending(struct kvm_vcpu *v);          /* the vector to deliver now (past the PPR), or -1 */
void lapic_ack(struct kvm_vcpu *v, int vec);    /* delivered: IRR to ISR */
void lapic_timer_check(struct kvm_vcpu *v, uint64_t now);
int lapic_accepts_extint(struct kvm_vcpu *v);   /* LINT0 takes the PIC's interrupts */
void lapic_set_tpr(struct kvm_vcpu *v, uint64_t cr8);
uint64_t lapic_get_tpr(struct kvm_vcpu *v);
void lapic_x2_enter(struct kvm_vcpu *v);           /* IA32_APIC_BASE's EXTD set: the x2APIC's LDR */
int lapic_x2_rdmsr(struct kvm_vcpu *v, uint32_t msr, uint64_t *val);       /* MSRs 0x800-0x8FF: 0, or -1 (#GP) */
int lapic_x2_wrmsr(struct kvm_vcpu *v, uint32_t msr, uint64_t x);  /* -1 #GP, 0, or a level EOI's vector + 1 */
long lapic_msi(struct kvm_vm *vm, uint32_t addr_lo, uint32_t data);  /* an MSI delivered: >0 delivered, 0 none took it */
long kvm_set_gsi_routing(struct kvm_vm *vm, uint64_t arg);
long kvm_irqfd(struct kvm_vm *vm, uint64_t arg);
void kvm_irqfd_release(struct kvm_vm *vm);
void kvm_kick(struct kvm_vcpu *v);              /* kvm.c: out of the guest, or awake from HLT, to look */
uint64_t clock_ns(void);
#endif

/* Rainyday aarch64: /dev/kvm's insides, shared by kvm.c and vgic.c (tickets
   0166, 0167). The ABI's structures are Linux's: facts of the interface. */
#ifndef RAINYDAY_ARCH_KVM_ARM_H
#define RAINYDAY_ARCH_KVM_ARM_H
#include <stdint.h>
#include "asm/fpu.h"
#include "asm/smp.h"
#include "kvm_hyp.h"

/* kvm_run: the page the VMM maps from the vCPU's descriptor */
struct kvm_run {
    uint8_t request_interrupt_window, immediate_exit, padding1[6];
    uint32_t exit_reason;
    uint8_t ready_for_interrupt_injection, if_flag;
    uint16_t flags;
    uint64_t cr8, apic_base;
    union {
        struct { uint64_t hardware_entry_failure_reason; uint32_t cpu; } fail_entry;
        struct { uint64_t phys_addr; uint8_t data[8]; uint32_t len; uint8_t is_write; } mmio;
        struct { uint32_t suberror, ndata; uint64_t data[16]; } internal;
        struct { uint32_t type, ndata; uint64_t data[16]; } system_event;
        char padding[256];
    };
    uint64_t kvm_valid_regs, kvm_dirty_regs;
    char s[2048];
};
#define KVM_EXIT_MMIO           6
#define KVM_EXIT_FAIL_ENTRY     9
#define KVM_EXIT_INTR           10
#define KVM_EXIT_INTERNAL_ERROR 17
#define KVM_EXIT_SYSTEM_EVENT   24
#define KVM_SYSTEM_EVENT_SHUTDOWN 1
#define KVM_SYSTEM_EVENT_RESET    2

#define KVM_VCPUS     16
#define KVM_SLOTS     64
#define KVM_IOEVENTFDS 64
#define KVM_IRQFDS    64
#define NVLPI         1024              /* and its message interrupts (vits.c) */
#define KVM_GSIS      1024
#define GICV_SIZE     0x2000             /* a GICv2's CPU interface */
#define VIRQS         1024              /* a guest's interrupts: 16 messages, 16 of the CPU's own, the shared ones */

struct kvm_slot { int used; uint32_t flags; uint64_t gpa, size, hva; };
struct kvm_ioev { int used, match; uint32_t len; uint64_t addr, datamatch; struct file *ev; };
struct kvm_route { uint8_t used, msi; uint32_t pin, dev, event; };      /* a GSI: a shared interrupt's line, or a message */
struct kvm_irqfd_ent { int used; uint32_t gsi; struct kvm_vm *vm; struct file *ev; };

/* one interrupt as the guest's distributor has it. Pending: latched (an
   edge, a message, written so), or a level line that is up */
struct virq {
    uint8_t enabled, latch, line, active, edge, prio;
    uint8_t target;                     /* the vCPU it goes to (shared ones) */
    int8_t on;                          /* the vCPU it is active on, while it is */
};

struct kvm_vm {
    int refs, nvcpu;
    struct mm *mm;                      /* the VMM's */
    uint64_t root;                      /* the second stage's two top tables */
    int vmid;
    uint64_t mapped, cntvoff;
    int ran;                            /* a vCPU has been in */
    uint64_t id_less[56];               /* ID registers (CRm 1..7, op2): what the VMM took out of them */
    struct kvm_slot slot[KVM_SLOTS];
    struct kvm_ioev ioev[KVM_IOEVENTFDS];
    struct kvm_irqfd_ent irqfd[KVM_IRQFDS];
    struct kvm_vcpu *vcpu[KVM_VCPUS];
    uint8_t last[MAXCPU];               /* which of them each real CPU ran last, plus 1 */
    /* the interrupt controller (vgic.c) */
    int vgic, vgic_ready, nirqs, dist_on;       /* vgic: its version */
    uint64_t dist_gpa, redist_gpa;      /* ~0: not said yet; a GICv2's redist_gpa: its CPU interface */
    struct virq *spi;                   /* [VIRQS + NVLPI]: the shared ones from 32 on, then the LPIs */
    uint64_t hot[(VIRQS + NVLPI) / 64]; /* those of them to look at: pending or active, perhaps */
    struct kvm_its *its;
    struct kvm_route *route;            /* [KVM_GSIS]; 0: GSI n is shared interrupt 32 + n */
};

struct kvm_vcpu {
    struct kvm_vm *vm;
    struct hyp_ctx *c;
    int id, cpu, inited, off, wfi;      /* off: by PSCI; wfi: halted */
    int owner;                          /* a thread is in KVM_RUN */
    volatile int in_guest, blocked;
    struct inode *runip;
    struct kvm_run *run;
    struct fpstate fp __attribute__((aligned(16)));
    uint64_t cntp_ctl, cntp_cval;       /* the physical timer: emulated */
    int mmio, mmio_reg, mmio_len, mmio_sext, mmio_wide;         /* a load the VMM answers */
    struct virq priv[32];
    uint64_t propbaser, pendbaser;      /* its redistributor's: the LPIs' tables */
    int lpis_on;
    uint64_t spsr_32[4];                /* (32-bit modes': kept, of no use) */
    uint8_t lr_latch[16];
    int lr_irq[16], nlr_used;           /* what was put in each list register */
    uint8_t sgi_src[16], sgi_on[16];    /* (GICv2) each message: the vCPUs it waits from, a bit each; whose is active */
    int vt_hw;                          /* the timer's interrupt is active in the real GIC, for this guest */
};

/* kvm.c */
void kvm_kick(struct kvm_vcpu *v);      /* something for it: out of the guest, or awake */
uint64_t kvm_mpidr(int id);
int kvm_gpa_read(struct kvm_vcpu *v, uint64_t gpa, void *buf, uint64_t n);      /* the guest's memory; -1: none there */
int kvm_timer_line(struct kvm_vcpu *v, int physical);   /* up: enabled, not masked, due */
extern int kvm_nlr, kvm_nap;            /* what this machine's GIC has for guests */
extern volatile uint8_t *kvm_gich;      /* a GICv2's registers for that; 0: a GICv3 (hyp.S) */

/* vgic.c */
int vgic_create(struct kvm_vm *vm, int version);
void vgic_free(struct kvm_vm *vm);
void vgic_vcpu_reset(struct kvm_vcpu *v);
long vgic_attr(struct kvm_vm *vm, int what, uint32_t group, uint64_t attr, uint64_t arg);      /* what: 0 set, 1 get, 2 has */
int vgic_mmio(struct kvm_vcpu *v, uint64_t gpa, int len, int write, uint64_t *val);    /* 1: its */
void vgic_line(struct kvm_vm *vm, int vcpu, int irq, int up);
void vgic_pulse(struct kvm_vm *vm, int irq);
void vgic_sgi(struct kvm_vcpu *v, uint64_t sgi1r);
int vgic_any(struct kvm_vcpu *v);       /* one it would take now */
void vgic_load(struct kvm_vcpu *v);     /* before an entry: the list registers */
void vgic_store(struct kvm_vcpu *v);    /* after it */
void vgic_hw_in(struct hyp_ctx *c);     /* a GICv2: what hyp.S does for a GICv3, just around the entry */
void vgic_hw_out(struct hyp_ctx *c);
void vgic_told(struct kvm_vm *vm, int i);       /* spi[i] changed: whom it may concern, told */

/* vits.c */
int vits_create(struct kvm_vm *vm);
void vits_free(struct kvm_vm *vm);
long vits_attr(struct kvm_vm *vm, int what, uint32_t group, uint64_t attr, uint64_t arg);
int vits_msi(struct kvm_vm *vm, uint32_t dev, uint32_t event);
int vits_intid(struct kvm_vm *vm, int i);       /* an LPI's number */
int vits_mmio(struct kvm_vcpu *v, uint64_t gpa, int write, uint32_t *val);
#endif

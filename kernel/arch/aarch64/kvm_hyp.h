/* Rainyday aarch64: a vCPU's page, shared by kvm.c (EL1) and hyp.S (EL2): its
   offsets for the assembly. hyp.S reaches it by its physical address; its
   end is hyp.S's stack while the guest runs. */
#ifndef RAINYDAY_ARCH_KVM_HYP_H
#define RAINYDAY_ARCH_KVM_HYP_H

/* HVC from the kernel: x0 what, x1.. its arguments; x0 the answer */
#define HYP_INIT 1                      /* x1 the tables, x2 TCR_EL2, x3 MAIR_EL2: this CPU's EL2 with its MMU on; answers ICH_VTR_EL2 */
#define HYP_RUN  2                      /* x1 a vCPU's page: 0 back from the guest, HYP_COLD: HYP_INIT first */
#define HYP_TLBI 3                      /* x1 a VTTBR_EL2: that VM's translations forgotten, on every CPU */
#define HYP_OFF  4                      /* this CPU's EL2 MMU off again: its tables are about to go (hibernate.c) */
#define HYP_COLD 0xC01D

#define HC_X      0x000                 /* x0..x30 */
#define HC_PC     0x0F8
#define HC_PSTATE 0x100
#define HC_ESR    0x108
#define HC_FAR    0x110
#define HC_HPFAR  0x118
#define HC_CODE   0x120
#define HC_VTTBR  0x128
#define HC_VTCR   0x130
#define HC_HCR    0x138
#define HC_MDCR   0x140
#define HC_VMPIDR 0x148
#define HC_CNTVOFF 0x150
#define HC_CNTV_CTL 0x158
#define HC_CNTV_CVAL 0x160
#define HC_ICH_HCR 0x168
#define HC_ICH_VMCR 0x170
#define HC_NLR    0x178                 /* how many of lr[] */
#define HC_NAP    0x180                 /* how many of ap1r[] there are: 1, 2, 4; 0: no GICv3, its registers not touched */
#define HC_AP1R   0x188                 /* 4 */
#define HC_LR     0x1A8                 /* 16 */
#define HC_MISR   0x228
#define HC_SYS    0x240                 /* the guest's EL1 registers (hyp.S EL1_REGS' order) */
#define HC_HSYS   0x340                 /* the kernel's */
#define HC_HOST   0x440                 /* its x19..x30, ELR, SPSR, HCR, MDCR */

/* why the guest stopped (HC_CODE) */
#define HYP_SYNC   0
#define HYP_IRQ    1
#define HYP_SERROR 2

#ifndef __ASSEMBLER__
#include <stdint.h>
enum { S_SCTLR, S_CPACR, S_TTBR0, S_TTBR1, S_TCR, S_ESR, S_AFSR0, S_AFSR1, S_FAR, S_MAIR, S_VBAR, S_CONTEXTIDR,
       S_AMAIR, S_CNTKCTL, S_PAR, S_TPIDR1, S_TPIDR0, S_TPIDRRO, S_SP1, S_ELR1, S_SPSR1, S_MDSCR, S_CSSELR, S_SP0, NSYS };

struct hyp_ctx {
    uint64_t x[31], pc, pstate, esr, far, hpfar, code;
    uint64_t vttbr, vtcr, hcr, mdcr, vmpidr, cntvoff, cntv_ctl, cntv_cval;
    uint64_t ich_hcr, ich_vmcr, nlr, nap, ap1r[4], lr[16], misr, pad[2];
    uint64_t sys[32], host_sys[32], host[16];
    uint8_t stack[4096 - 0x4C0];
};
_Static_assert(__builtin_offsetof(struct hyp_ctx, code) == HC_CODE, "HC_CODE");
_Static_assert(__builtin_offsetof(struct hyp_ctx, ap1r) == HC_AP1R, "HC_AP1R");
_Static_assert(__builtin_offsetof(struct hyp_ctx, misr) == HC_MISR, "HC_MISR");
_Static_assert(__builtin_offsetof(struct hyp_ctx, sys) == HC_SYS, "HC_SYS");
_Static_assert(__builtin_offsetof(struct hyp_ctx, host) == HC_HOST, "HC_HOST");
_Static_assert(sizeof(struct hyp_ctx) == 4096, "a page");
#endif
#endif

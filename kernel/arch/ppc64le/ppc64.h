/* Rainyday ppc64le: special registers, hypervisor and firmware calls, for this
   directory (Power ISA 3.0B book III; PAPR, the interface of an IBM
   partition, which QEMU's pseries machine has). */
#ifndef RAINYDAY_ARCH_PPC64_H
#define RAINYDAY_ARCH_PPC64_H

#define SPR_DSCR   3
#define SPR_DSISR  18
#define SPR_DAR    19
#define SPR_DEC    22
#define SPR_SRR0   26
#define SPR_SRR1   27
#define SPR_AMR    29
#define SPR_PID    48
#define SPR_IAMR   61
#define SPR_FSCR   153
#define SPR_VRSAVE 256
#define SPR_PVR    287
#define SPR_PIR    1023
#define SPR_TAR    815
#define SPR_TRIG2  882
#define AMR_BLOCKED 0xC000              /* << 48: no reads or writes of a program's pages by the kernel */

/* the hypervisor's calls */
#define H_GET_TERM_CHAR 0x54
#define H_PUT_TERM_CHAR 0x58
#define H_EOI           0x64
#define H_CPPR          0x68
#define H_IPI           0x6C
#define H_XIRR          0x74
#define H_CEDE          0xE0
#define H_GET_CPU_CHARACTERISTICS 0x1C8
#define H_SET_MODE      0x31C
#define H_REGISTER_PROC_TBL 0x37C

/* struct cpu_entry's (asm/smp.h), for the .S files */
#define CPU_FLUSH       72
#define CPU_FLUSH_ENTRY 80
#define CPU_FLUSH_COPY  88

/* a load does not go ahead on what an earlier store left (eieio with its hint
   bit, POWER9 on): between a program and the kernel, both ways (0163) */
#define STORE_BARRIER .long 0x7E0006AC

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "asm/trap.h"
#include "../common/common.h"

#define spr_read(r) ({ uint64_t v_; __asm__ volatile ("mfspr %0, %1" : "=r"(v_) : "i"(r) : "memory"); v_; })
#define spr_write(r, v) __asm__ volatile ("mtspr %0, %1" : : "i"(r), "r"((uint64_t)(v)) : "memory")

/* the hypervisor's calls (entry.S): the status; r4..r6 of its answer in out, if not 0 */
long hcall(uint64_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t out[3]);

/* a firmware call: big-endian, 32 bits, translation off (entry.S) */
void fw_enter(void *args, uint64_t entry, uint64_t r4);
int rtas_token(const char *name);       /* -1: this machine has no such service */
/* RTAS (rtas.c): its status, further answers in out */
int rtas_call(int token, int nargs, int nret, uint32_t *out, ...);
extern uint64_t rtas_base, rtas_entry, rtas_size;       /* prom.c */

void isync_all(void);
void irq_count(int what);               /* one of the CPU's own: 0 timer, 1 a message */
extern uint32_t pci_buid_hi, pci_buid_lo;               /* rtas.c: the PCI host bridge, as RTAS names it */
int xics_init(void);
void xics_cpu_init(void);
void xics_handle(void);
void xics_suspend(void);                /* hibernation: every source off; */
void xics_resume(void);                 /* those on before again; */
void xics_msi_resume(void);             /* and the devices' messages, once their configuration is back */
void ipi_handle(void);                  /* smp.c */
void mmu_cpu_init(void);                /* vm.c */
int cpu_flaws_param(const char *w);     /* cpuinfo.c: no_rfi_flush, rfi_flush=ori: 1 */
void cpu_flaws_init(void);
extern int branch_flush;                /* at each change of program: 0 nothing, 1 the CPU helps, 2 by itself */
void flush_branches(int how);           /* entry.S */
const char *cpu_vulnerability(const char *name);        /* (sysfs.c) */
extern int cpu_isa31;                   /* cpuinfo.c */
void cpuinfo_init(void);
struct proc;
void fpu_reload(struct proc *p);
#endif
#endif

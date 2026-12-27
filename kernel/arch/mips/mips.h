/* Rainyday mips: coprocessor 0's registers, and what this directory's files
   share (MIPS32 Architecture For Programmers, volume III). */
#ifndef RAINYDAY_ARCH_MIPS_H
#define RAINYDAY_ARCH_MIPS_H

#define C0_INDEX    $0
#define C0_ENTRYLO0 $2
#define C0_ENTRYLO1 $3
#define C0_CONTEXT  $4
#define C0_PAGEMASK $5
#define C0_WIRED    $6
#define C0_BADVADDR $8
#define C0_COUNT    $9
#define C0_ENTRYHI  $10
#define C0_COMPARE  $11
#define C0_STATUS   $12
#define C0_CAUSE    $13
#define C0_EPC      $14
#define C0_EBASE    $15, 1
#define C0_CONFIG   $16
#define C0_CONFIG1  $16, 1

#define ST_IE   0x00000001
#define ST_EXL  0x00000002
#define ST_UM   0x00000010              /* user mode */
#define ST_IM   0x0000FF00              /* the interrupt lines let through */
#define ST_IM_PIC   0x00000400          /* the board's controller, on the CPU's line 2 */
#define ST_IM_IPI   0x00000800          /* messages from other CPUs, by the GIC: line 3 */
#define ST_IM_TIMER 0x00008000          /* Count reached Compare: line 7 */
#define ST_BEV  0x00400000              /* the firmware's vectors */
#define ST_CU0  0x10000000              /* these registers for a program: never (the kernel has them anyway) */
#define ST_CU1  0x20000000              /* the floating-point unit, if there is one: always a program's */
#define ST_KERNEL ST_CU1

/* the TLB's page sizes (PageMask) */
#define PM_1M   0x001FE000              /* (a pair of them: 2 MiB) */

#define KSEG0   0x80000000              /* the first 512 MiB, cached */
#define KSEG1   0xA0000000              /* and not cached: registers */

#ifdef __ASSEMBLER__
/* this CPU's struct cpu_entry (asm/smp.h) */
        .macro  CPU_ENTRY reg, tmp
        mfc0    \reg, C0_CONTEXT
        lui     \tmp, %hi(cpu_entries)
        srl     \reg, \reg, CONTEXT_CPU_SHIFT
        sll     \reg, \reg, CE_SHIFT
        addu    \reg, \reg, \tmp
        addiu   \reg, \reg, %lo(cpu_entries)
        .endm
#endif

#ifndef __ASSEMBLER__
#include <stdint.h>

#define read_c0(reg, sel) ({ uint32_t v_; \
        __asm__ volatile ("mfc0 %0, $" #reg ", " #sel : "=r"(v_)); v_; })
#define write_c0(v, reg, sel) \
        __asm__ volatile ("mtc0 %0, $" #reg ", " #sel "\n\tehb" : : "r"((uint32_t)(v)) : "memory")

struct trapframe;
extern int fpu_there, tls_there;        /* cpu.c: the CPU has an FPU; a register for the TLS pointer */
uint64_t boot_noise(void);
void irq_handle(uint32_t pending, int user);    /* malta.c */
int malta_irq_init(void);
void cache_colours(void);               /* vm.c */
void caches_all(void);                  /* the data cache written back, both emptied */
void secondary_setup(void);             /* smp.c: a CPU just started: its registers, and Count as the others' */
void cps_init(void);                    /* smp.c */
void gic_cpu_setup(void);
void ipi_handle(void);
void cycles_from(uint64_t v);           /* timer.c: a new CPU: what the counter is with its upper half */
int insn_emulate(struct trapframe *tf); /* insn.c: 1 done, 0 not one of them; -1: its address is bad */
int insn_next(struct trapframe *tf, int slot, uint32_t w);      /* past an instruction; w: the branch it is behind, with slot */
int fp_emulate(struct trapframe *tf);   /* fpemu.c */
uint32_t fpu_fir(void);
#endif
#endif

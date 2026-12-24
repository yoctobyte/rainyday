/* Rainyday riscv64: the F and D registers of a process (fpu.S), and the
   vector ones (V 1.0) where the CPU has them: a program's sstatus.VS is off
   until its first vector instruction (thread.c, vector_first_use), so those
   that use none pay nothing. */
#ifndef RAINYDAY_ASM_FPU_H
#define RAINYDAY_ASM_FPU_H
#include <stdint.h>

struct fpstate {                        /* (Linux's struct __riscv_d_ext_state) */
    uint64_t f[32];
    uint32_t fcsr, pad;
} __attribute__((aligned(16)));

struct vstate {                         /* (Linux's struct __riscv_v_ext_state, less its pointer) */
    unsigned long vstart, vl, vtype, vcsr, vlenb;
    uint8_t v[];                        /* v0..v31, vlenb bytes each */
};
extern unsigned vlenb;                  /* bytes in a vector register; 0: no vectors for programs */
#define VLENB_MAX 128                   /* a state is in the thread's stack block: longer ones are not offered */
#define VSTATE_SIZE (sizeof(struct vstate) + 32UL * vlenb)

/* (sstatus.VS on, any value but off) */
void vector_save(struct vstate *area);
void vector_restore(const struct vstate *area);
unsigned vector_length(void);           /* the CSR vlenb */

void fpu_save(struct fpstate *area);
void fpu_restore(const struct fpstate *area);
#endif

/* Gibux x86-64: the x87/SSE/AVX state of a process (fpu.c). With XSAVE,
   the area is XSAVE's standard form, fpu_size bytes, 64-aligned; without,
   FXSAVE's 512 bytes. */
#ifndef GIBUX_ARCH_X86_64_FPU_H
#define GIBUX_ARCH_X86_64_FPU_H
#include <stdint.h>

extern uint32_t fpu_size;               /* the area's size */
extern uint64_t fpu_xfeatures;          /* XCR0; 0: no XSAVE, FXSAVE's area */
extern uint32_t fpu_mxcsr_mask;         /* the MXCSR bits that may be set */
extern uint8_t *fpu_clean;              /* the state a program starts with */

void fpu_init(void);                    /* once, before the first process */
void fpu_save(void *area);
void fpu_restore(const void *area);
/* an area from user space (sigreturn, ptrace) made safe to restore: no
   reserved MXCSR bits; with XSAVE, only the features there are, standard
   form, a clean header */
void fpu_sanitize(uint8_t *area);

#define FP_XSTATE_MAGIC1 0x46505853u
#define FP_XSTATE_MAGIC2 0x46505845u
#endif

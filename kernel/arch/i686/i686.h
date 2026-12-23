/* Rainyday i686: what this directory's files share. */
#ifndef RAINYDAY_ARCH_I686_H
#define RAINYDAY_ARCH_I686_H

#include <stdint.h>

struct trapframe;
struct proc;
long i686_sigreturn(struct trapframe *tf);      /* signal.c: the frame without a siginfo */
long tls_set(struct proc *q, int idx, uint64_t uaddr, int any);         /* thread.c */
long tls_get(struct proc *q, int idx, uint64_t uaddr);
/* the x87 state as FSAVE has it (struct user_i387_struct: 27 words), from
   and to an FXSAVE image (signal.c) */
#define I387_WORDS 27
void i387_out(const uint8_t *fx, uint32_t w[I387_WORDS]);
void i387_in(uint8_t *fx, const uint32_t w[I387_WORDS]);

#endif

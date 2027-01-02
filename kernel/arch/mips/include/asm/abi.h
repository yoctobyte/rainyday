/* Rainyday mips: where its programs number things unlike everybody else's: made
   into the common numbers on the way in, and back (abi.c). */
#ifndef RAINYDAY_ASM_ABI_H
#define RAINYDAY_ASM_ABI_H

#include <stdint.h>

struct ktermios;
struct trapframe;
uint64_t tf_arg_raw(const struct trapframe *tf, int i); /* a call's argument as the program gave it */
#define ARCH_TERMIOS_PAD 4
uint64_t arch_ioctl(uint64_t req);      /* an ioctl's number */
void arch_termios_in(struct ktermios *k);       /* a program's struct termios, in place */
void arch_termios_out(struct ktermios *k);
static inline int arch_sockopt(int level, int opt) { (void)level; return opt; }  /* (done at the call's entry) */

int errno_out(int e);                   /* the kernel's positive error as a program knows it */
int errno_in(int e);
static inline int socktype_out(int t) { return t == 1 ? 2 : t == 2 ? 1 : t; }
uint32_t oflags_in(uint32_t f);         /* open(2)'s flags */
void arch_args_in(uint32_t nr, uint32_t *a, uint32_t sp);    /* a call's flags, types and options, in place */
uint32_t oflags_out(uint32_t f);

#endif

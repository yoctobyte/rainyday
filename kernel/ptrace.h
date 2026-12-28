/* Rainyday: what ptrace.c asks of the arch: a stopped thread's registers
   (arch/<arch>/ptrace_regs.c). None of these touches user memory. */
#ifndef RAINYDAY_PTRACE_H
#define RAINYDAY_PTRACE_H
#include <stdint.h>

struct proc;
struct trapframe;

#define NT_PRSTATUS 1
#define NT_PRFPREG  2
#define PTRACE_EVENT_SECCOMP 7

/* a register set (NT_*): its size, or -EINVAL, -ENODEV */
long arch_regset_size(uint64_t type);
void arch_regset_get(struct proc *q, uint64_t type, uint8_t *x);        /* all of it */
/* the first n bytes of it set from x (size bytes of room); the rest stays */
long arch_regset_set(struct proc *q, uint64_t type, uint8_t *x, uint64_t n);
/* is req an older request for a register set (GETREGS)? which, get or set */
int arch_ptrace_old(long req, uint64_t *type, int *set);

long arch_peekuser(struct proc *q, uint64_t off, uint64_t *v);  /* struct user */
long arch_pokeuser(struct proc *q, uint64_t off, uint64_t v);
/* the requests only this arch has (-EIO: not one); an answer: v, for the
   tracer's address *at */
long arch_ptrace(struct proc *q, long req, uint64_t addr, uint64_t data, uint64_t *v, uint64_t *at);

/* is q stopped before a system call (its entry, seccomp's question): what
   the tracer writes to the number's register is the call made */
int ptrace_at_call(const struct proc *q);

void arch_ptrace_step(struct proc *q, int on);  /* one instruction, then SIGTRAP */
void arch_ptrace_syscall(struct trapframe *tf); /* at such a stop: the frame as a tracer expects it */

#endif

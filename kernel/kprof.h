/* kprof: where the kernel's time goes (kprof.c) */
#ifndef KPROF_H
#define KPROF_H
#include <stdint.h>
struct proc;
extern int kprof_on;
void kprof_add(struct proc *p, int what, uint64_t ns);   /* what: syscall nr, 100000 + vector */
void kprof_set(int run);                /* 1: clear and start; 0: stop */
int kprof_line(int k, char *b, int n);  /* the report's line k; 0 past the end */
#endif

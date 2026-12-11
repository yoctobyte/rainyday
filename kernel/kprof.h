/* kprof: the kernel's sampling profiler (kprof.c) */
#ifndef KPROF_H
#define KPROF_H
#include <stdint.h>
void kprof_sample(uint64_t pc);         /* the timer, in kernel mode */
void kprof_set(int run);                /* 1: clear and start; 0: stop */
uint64_t kprof_get(uint64_t k);         /* sample k; 0 past the end */
#endif

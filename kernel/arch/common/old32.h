#ifndef RAINYDAY_ARCH_COMMON_OLD32_H
#define RAINYDAY_ARCH_COMMON_OLD32_H
#include <stdint.h>
struct trapframe;
/* old32.c: Linux's first system calls, those with a newer one after them; -ENOSYS: not one */
long old32_call(struct trapframe *tf, uint64_t nr);
#endif

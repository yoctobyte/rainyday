/* bpf(2) for device programs on cgroups (bpfdev.c, ticket 0202) */
#ifndef RAINYDAY_BPFDEV_H
#define RAINYDAY_BPFDEV_H
#include <stdint.h>
#include "config.h"
struct cgdev;                           /* the programs on a cgroup */
#define DEV_MKNOD 1
#define DEV_READ  2
#define DEV_WRITE 4
#ifdef CONFIG_BPFDEV
long sys_bpf(int cmd, unsigned long attr, unsigned size);
void bpfprog_close(void *prog);         /* a program's descriptor closed */
void cgdev_drop(struct cgdev *d);       /* the cgroup goes */
int cgdev_allowed(uint32_t mode, uint32_t rdev, int access);    /* may the current process? 0 or -EPERM */
#else
static inline long sys_bpf(int cmd, unsigned long attr, unsigned size) { (void)cmd; (void)attr; (void)size; return -38; }
static inline void bpfprog_close(void *prog) { (void)prog; }
static inline void cgdev_drop(struct cgdev *d) { (void)d; }
static inline int cgdev_allowed(uint32_t mode, uint32_t rdev, int access) { (void)mode; (void)rdev; (void)access; return 0; }
#endif
#endif

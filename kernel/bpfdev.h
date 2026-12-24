/* bpf(2) for device and packet programs on cgroups (bpfdev.c, ticket 0206) */
#ifndef RAINYDAY_BPFDEV_H
#define RAINYDAY_BPFDEV_H
#include <stddef.h>
#include <stdint.h>
#include "config.h"
struct cgdev;                           /* the programs on a cgroup, of one kind */
struct cgroup;
#define DEV_MKNOD 1
#define DEV_READ  2
#define DEV_WRITE 4
#ifdef CONFIG_BPFDEV
long sys_bpf(int cmd, unsigned long attr, unsigned size);
void bpfprog_close(void *x);            /* a program's or a map's descriptor closed */
int bpf_is_map(const void *x);
void cgdev_drop(struct cgdev **all);    /* the cgroup goes */
extern int cgskb_on;                    /* packet programs attached */
int cgskb_allowed(struct cgroup *cg, int egress, const uint8_t *pkt, size_t len, int ifindex);  /* may a socket of cg's? */
int cgdev_allowed(uint32_t mode, uint32_t rdev, int access);    /* may the current process? 0 or -EPERM */
#else
static inline long sys_bpf(int cmd, unsigned long attr, unsigned size) { (void)cmd; (void)attr; (void)size; return -38; }
#define cgskb_on 0
static inline void bpfprog_close(void *x) { (void)x; }
static inline int bpf_is_map(const void *x) { (void)x; return 0; }
static inline void cgdev_drop(struct cgdev **all) { (void)all; }
static inline int cgskb_allowed(struct cgroup *cg, int egress, const uint8_t *pkt, size_t len, int ifindex) { (void)cg; (void)egress; (void)pkt; (void)len; (void)ifindex; return 1; }
static inline int cgdev_allowed(uint32_t mode, uint32_t rdev, int access) { (void)mode; (void)rdev; (void)access; return 0; }
#endif
#endif

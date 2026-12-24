/* Rainyday: core dumps (coredump.c; ticket 0213). */
#ifndef RAINYDAY_COREDUMP_H
#define RAINYDAY_COREDUMP_H
#include "config.h"
#include <stdint.h>
#include <stddef.h>

struct proc;
struct inode;

#ifdef CONFIG_COREDUMP
#define COREDUMP 1
int coredump(int sig);                  /* the calling process dies of sig: its core written? (1: yes) */
void coredump_park(struct proc *p);     /* at a thread's exit: while another writes the core, it waits */
/* /proc/sys/kernel/core_pattern, core_uses_pid, core_pipe_limit (ip->arg 0, 1, 2) */
long sysctl_core(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write);
#else
#define COREDUMP 0
static inline int coredump(int sig) { (void)sig; return 0; }
static inline void coredump_park(struct proc *p) { (void)p; }
static inline long sysctl_core(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write)
{
    (void)ip, (void)off, (void)buf, (void)n, (void)write;
    return 0;
}
#endif
#define CORE_FILTER 0x33                /* what goes in unless coredump_filter says else: anonymous memory, private
                                           and shared, the first page of ELF files (and private huge pages) */
#endif

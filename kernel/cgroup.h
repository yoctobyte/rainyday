/* cgroup v2 (cgroup.c) */
#ifndef CGROUP_H
#define CGROUP_H
#include <stddef.h>
#include <stdint.h>
struct proc;
struct inode;
int cgroup_can_fork(struct proc *parent);       /* -EAGAIN: a pids.max on the way */
void cgroup_fork(struct proc *child, struct proc *parent);
void cgroup_exit(struct proc *p);
extern int cgroup_cpu_quotas;                   /* cgroups with a cpu.max or a cpu.weight not 100 */
extern int cgroup_io_on;                        /* cgroups with the io controller on: blk_io counts */
void cgroup_io(uint32_t rdev, uint64_t bytes, int write);  /* a transfer of the whole disk rdev's: counted, held while io.max says so */
uint64_t cgroup_cpus(struct proc *p);          /* its cpuset's effective CPUs */
void cgroup_cpus_apply(struct proc *p);         /* cpus_allowed again: what it asked within those */
extern int cgroup_freezing;                     /* cgroups with cgroup.freeze 1 */
struct trapframe;
void cgroup_freeze_wait(struct trapframe *tf);  /* user return's: stopped while its cgroup is frozen */
void cgroup_cpu_wait(void);                     /* current counted for them, held while its quota is used up or (cpu.weight) it is ahead of a sibling that waits */
int cgroup_clone_into(struct inode *dir);       /* clone3's CLONE_INTO_CGROUP, before the fork */
void cgroup_clone_done(void);                   /* after it */
long cgroup_describe(struct proc *p, char *buf, size_t n);     /* /proc/<pid>/cgroup */
int cgroup_mkdir(struct inode *dir, struct inode *ip);
int cgroup_rmdir(struct inode *ip);
struct inode *cgroup_root(void);
struct cgroup;
struct cgroup *cgroup_ns_take(struct proc *p);  /* a new cgroup namespace's root: p's cgroup, held */
void cgroup_ns_drop(struct cgroup *cg);
struct cgroup *cgroup_current(void);            /* the current process's */
struct cgroup *cgroup_parent(struct cgroup *cg);
struct cgroup *cgroup_of_fd(long fd);           /* a cgroup's directory, open: 0 if it is none */
struct cgdev;
enum { SLOT_DEVICE, SLOT_INGRESS, SLOT_EGRESS, CGROUP_SLOTS };
struct cgdev **cgroup_progs(struct cgroup *cg); /* its programs, one list a slot (bpfdev.c) */
struct cgroup *cgroup_hold(struct cgroup *cg);  /* (a socket's: the cgroup it was made in) */
void cgroup_put(struct cgroup *cg);
struct inode *cgroup_mount_root(void);          /* what a cgroup2 mount shows: the caller's namespace's root */
#endif

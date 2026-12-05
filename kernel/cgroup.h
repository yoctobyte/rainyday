/* cgroup v2 (cgroup.c) */
#ifndef CGROUP_H
#define CGROUP_H
#include <stddef.h>
struct proc;
struct inode;
int cgroup_can_fork(struct proc *parent);       /* -EAGAIN: a pids.max on the way */
void cgroup_fork(struct proc *child, struct proc *parent);
void cgroup_exit(struct proc *p);
int cgroup_clone_into(struct inode *dir);       /* clone3's CLONE_INTO_CGROUP, before the fork */
void cgroup_clone_done(void);                   /* after it */
long cgroup_describe(struct proc *p, char *buf, size_t n);     /* /proc/<pid>/cgroup */
int cgroup_mkdir(struct inode *dir, struct inode *ip);
int cgroup_rmdir(struct inode *ip);
struct inode *cgroup_root(void);
struct cgroup;
struct cgroup *cgroup_ns_take(struct proc *p);  /* a new cgroup namespace's root: p's cgroup, held */
void cgroup_ns_drop(struct cgroup *cg);
struct inode *cgroup_mount_root(void);          /* what a cgroup2 mount shows: the caller's namespace's root */
#endif

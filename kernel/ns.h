/* Namespaces (ns.c) */
#ifndef NS_H
#define NS_H
#include <stdint.h>
#include <stddef.h>
#include "fs.h"

#define NS_CGROUP 0
#define NS_IPC    1
#define NS_MNT    2
#define NS_NET    3
#define NS_PID    4
#define NS_TIME   5
#define NS_USER   6
#define NS_UTS    7
#define NS_KINDS  8

struct ns {
    int kind;
    int refs;                   /* processes and threads in it */
    struct inode inode;         /* its file (nsfs): inode number = the namespace's number */
    union {
        struct { char host[65], domain[65]; } uts;
        struct {
            struct ipc_space *space;    /* System V IPC (ipc.c) */
            struct inode *mqroot;       /* POSIX message queues (mqueue.c) */
            int mqueues;
        } ipc;
        struct { struct mount *root; } mnt;     /* its bottom mount (fs/mount.c) */
    };
};

struct proc;
struct file;
struct ipc_space;
struct ipc_space *ipc_space_new(void);
void ipc_space_free(struct ipc_space *sp);
struct inode *mqueue_new_root(void);
void mqueue_root_free(struct inode *root);
struct ns *ns_of(struct proc *p, int kind);         /* (the first one when p has none of its own) */
struct ns *ns_of_inode(struct inode *ip);           /* a namespace file's, or 0 */
const char *ns_kind_name(int kind);
uint64_t ns_flag(int kind);                         /* its CLONE_NEW* */
int ns_clone_check(uint64_t flags);                 /* 0, -EINVAL, -EPERM */
int ns_fork(struct proc *c, struct proc *p, uint64_t flags);
void ns_exit(struct proc *p);
int ns_unshare(uint64_t flags);
long sys_setns(long fd, uint64_t nstype);
long ns_ioctl(struct file *f, uint64_t req, uint64_t arg);
long ns_link_text(struct ns *ns, char *buf, size_t n);
struct mount *mount_ns_copy(struct ns *from, struct ns *to);
void mount_ns_free(struct ns *ns);
void mount_ns_translate(struct path *p);       /* into the namespace just copied */
#endif

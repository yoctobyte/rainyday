/* Namespaces (ns.c) */
#ifndef NS_H
#define NS_H
#include "config.h"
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

int ns_file(const struct inode *ip);   /* a namespace's file (ns.c) */
#define NSFS_DEV 4                      /* st_dev of every namespace file (0:4) */
#define NSFS_MAGIC 0x6e736673           /* (their statfs type: systemd tells namespace files by it) */

struct ns {
    int kind;
    int refs;                   /* processes and threads in it */
    uint32_t owner;             /* the euid that made it (a user namespace's owner: NS_GET_OWNER_UID) */
    struct inode inode;         /* its file (nsfs): inode number = the namespace's number */
    union {
        struct { char host[65], domain[65]; } uts;
        struct {
            struct ipc_space *space;    /* System V IPC (ipc.c) */
            struct inode *mqroot;       /* POSIX message queues (mqueue.c) */
            int mqueues;
        } ipc;
        struct { struct mount *root; } mnt;     /* its bottom mount (fs/mount.c) */
        struct {
            char map[2][5 * 33 + 3];    /* uid_map, gid_map as written ("" : not yet): up to 5 lines of 33 */
            int deny_groups;            /* setgroups: "deny" */
            int sandbox;                /* made unprivileged: a sandbox only (0209, ns.c) */
            uint32_t owner_gid;         /* its creator's egid (a sandbox's gid_map) */
        } user;
        struct {
            struct cgroup *root;        /* its root: the creator's cgroup then (cgroup.c); 0: the root */
        } cgroup;
        struct {
            struct netif *nif;          /* its loopback, routes, settings (the first's: netif, net/net.c) */
            struct ns *next_dying;      /* nobody left in it: on the way out (net_ns_dying) */
            int dying;
            int holds;                  /* sockets and packets in it (net_hold) */
        } net;
        struct {
            int level;                  /* 0: the first; a child's is its parent's + 1 */
            struct ns *parent;
            int next;                   /* the number its next process gets */
            int wrapped;                /* next went past pid_max once: numbers in use skipped */
            int init;                   /* (the global pid of) its process 1; 0: none yet */
            int dead;                   /* its init is gone: nothing new may join */
        } pid;
        struct {
            int64_t off[2][2];          /* CLOCK_MONOTONIC's, CLOCK_BOOTTIME's offset: {sec, nsec 0..1e9) */
            int entered;                /* a process is in it: the offsets are fixed (the first's always) */
        } time;
    };
};

struct proc;
struct file;
struct ipc_space;
struct ipc_space *ipc_space_new(void);
void ipc_space_free(struct ipc_space *sp);
struct inode *mqueue_new_root(void);
void mqueue_root_free(struct inode *root);
void mqueue_count_gone(int *count);    /* an IPC namespace's count is gone */
struct ns *ns_of(struct proc *p, int kind);         /* (the first one when p has none of its own) */
int userns_id_mapped(struct proc *p, int gid, uint32_t id);   /* does p's user namespace map it (the first: all) */
int userns_may_setgroups(struct proc *p);           /* setgroups not denied, gid_map written (but the first) */
/* network namespaces: a new one has a loopback (down) and nothing else */
long userns_map_rw(struct proc *p, int which, uint64_t off, void *buf, uint64_t n, int write);
                                                    /* /proc/<pid>/{uid,gid}_map (0, 1), setgroups (2) */
uint32_t userns_show(int which, uint32_t id);       /* an id as current's user namespace shows it:
                                                       itself inside the map (uid 0, gid 1), else 65534 */
struct ns *net_first(void);                         /* the first network namespace */
void net_hold(struct ns *net);                      /* a socket or a queued packet in it */
void net_put(struct ns *net);
struct ns *ns_of_inode(struct inode *ip);           /* a namespace file's, or 0 */
const char *ns_kind_name(int kind);
uint64_t ns_flag(int kind);                         /* its CLONE_NEW* */
int ns_clone_check(uint64_t flags);                 /* 0, -EINVAL, -EPERM */
int ns_fork(struct proc *c, struct proc *p, uint64_t flags);
/* time namespaces (ticket 0095): the one p's children go in (unshare's, setns'); the clock as current's
   namespace shows it (dir 1) or the host's for a time given in it (dir -1): MONOTONIC (RAW, COARSE) and
   BOOTTIME (ALARM) only; /proc/<pid>/timens_offsets */
struct ns *timens_children(struct proc *p);
int timens_initial(struct proc *p);
void timens_apply(int clock, int64_t *sec, int64_t *nsec, int dir);
long timens_offsets_rw(struct proc *p, uint64_t off, void *buf, uint64_t n, int write);
void ns_exit(struct proc *p);
int ns_unshare(uint64_t flags);
long sys_setns(long fd, uint64_t nstype);
long ns_ioctl(struct file *f, uint64_t req, unsigned long arg);
long ns_link_text(struct ns *ns, char *buf, size_t n);
struct mount *mount_ns_copy(struct ns *from, struct ns *to);
void mount_ns_free(struct ns *ns);
void mount_ns_translate(struct path *p);       /* into the namespace just copied */

/* pid namespaces. Pids inside the kernel are global (the first
   namespace's); these convert at the edge to user space, where a pid is
   as the calling process's namespace numbers it. */
#define PIDNS_LEVELS 32
struct ns *pidns_active(struct proc *p);        /* the one p is in */
struct ns *pidns_children(struct proc *p);      /* the one p's children go in */
int pidns_assign(struct proc *c);               /* c's numbers in its namespaces; -ENOMEM */
void pidns_release(struct proc *p);             /* p's slot freed: numbers nobody uses go */
int pid_nr_ns(int gpid, struct ns *ns);         /* gpid as ns sees it; 0: not seen there */
int pid_vnr(int gpid);                          /* ... as the caller sees it */
int pid_global(int vpid);                       /* the caller's vpid > 0, global; 0: none */
int pidns_contains(struct ns *outer, struct ns *inner);    /* inner is outer or below it */
int pidns_is_init(struct proc *p);              /* p's process is its namespace's 1 */
int pidns_levels(int gpid, struct ns *from, int *nrs, int max);  /* NSpid: from from down */
/* the sandbox-only namespace (0209): CONFIG_SANDBOX_NS=n leaves it out,
   /proc/sys/user/max_user_namespaces 0 turns it off */
#ifdef CONFIG_SANDBOX_NS
#define SANDBOX_NS 1
#else
#define SANDBOX_NS 0
#endif
struct proc;
int userns_sandboxed(struct proc *p);   /* p's user namespace is a sandbox one */
void ns_fork_caps(struct proc *c, uint64_t flags);    /* after cred_fork: a new sandbox namespace's sets */
extern int max_user_namespaces;         /* sandbox ones at most; 0: none */

#endif

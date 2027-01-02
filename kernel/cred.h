/* Rainyday: credentials and permission checks (cred.c). */
#ifndef RAINYDAY_CRED_H
#define RAINYDAY_CRED_H
#include <stdint.h>

struct inode;
struct proc;

#define NGROUPS 65536           /* (Linux's NGROUPS_MAX) */
uint32_t *groups_new(int n);    /* room for n, not yet anyone's (0: no memory) */
void groups_hold(uint32_t *g);
void groups_drop(uint32_t *g);
void groups_install(struct proc *p, uint32_t *g, int n);    /* (taken over; the old one dropped) */
#define S_ISUID 04000
#define S_ISGID 02000
#define S_ISVTX 01000

/* capabilities, as Linux numbers them */
#define CAP_CHOWN            0
#define CAP_DAC_OVERRIDE     1
#define CAP_DAC_READ_SEARCH  2
#define CAP_FOWNER           3
#define CAP_FSETID           4
#define CAP_KILL             5
#define CAP_SETGID           6
#define CAP_SETUID           7
#define CAP_SETPCAP          8
#define CAP_LINUX_IMMUTABLE  9
#define CAP_NET_BIND_SERVICE 10
#define CAP_NET_ADMIN        12
#define CAP_NET_RAW          13
#define CAP_IPC_LOCK         14
#define CAP_IPC_OWNER        15
#define CAP_SYS_RAWIO        17
#define CAP_SYS_CHROOT       18
#define CAP_SYS_PTRACE       19
#define CAP_SYS_ADMIN        21
#define CAP_SYS_BOOT         22
#define CAP_SYS_NICE         23
#define CAP_SYS_RESOURCE     24
#define CAP_SYS_TIME         25
#define CAP_SYS_TTY_CONFIG   26
#define CAP_MKNOD            27
#define CAP_LEASE            28
#define CAP_MAC_OVERRIDE     32
#define CAP_SYSLOG           34
#define CAP_LAST_CAP         40
#define CAP_FULL             ((1ULL << (CAP_LAST_CAP + 1)) - 1)
#define CAPBIT(c)            (1ULL << (c))

void cred_kernel(int on);               /* bracket the kernel's own file work */
int cred_is_kernel(void);               /* inside such a bracket */
int capable(int cap);                   /* in the current process's effective set (or the kernel) */
int has_cap(struct proc *p, int cap);
void cred_init(struct proc *p);         /* the first process: root, every capability */
void cred_fork(struct proc *c, struct proc *p);
long sys_capget(unsigned long hdr, unsigned long data);
long sys_capset(unsigned long hdr, unsigned long data);
long cap_prctl(int option, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
int in_group(uint32_t gid);
int may(struct inode *ip, int mask);    /* 4 read, 2 write, 1 search/execute */
int owner_or_root(struct inode *ip);
int may_delete(struct inode *dir, struct inode *victim);
void cred_new_inode(struct inode *dir, struct inode *ip);
extern int protected_hardlinks, protected_symlinks, protected_fifos, protected_regular; /* /proc/sys/fs */
int may_create_in_sticky(struct inode *dir, struct inode *ip);
int may_hardlink(struct inode *ip);     /* 0 or -EPERM */
int may_follow_link(struct inode *dir, struct inode *link);    /* 0 or -EACCES */
int cred_exec(struct proc *p, struct inode *ip, int nosuid);   /* 1: a secure exec (AT_SECURE) */
int cred_exec_check(struct proc *p, struct inode *ip, int nosuid);  /* -EPERM: its file caps cannot be had */
int cred_exec_gains(struct proc *p, struct inode *ip, int nosuid);  /* set-id or caps gained */
int may_signal(struct proc *q, int sig);
uint64_t cred_real_perm(struct proc *p);     /* cap_perm, or 0 in a sandbox namespace (0209) */

long sys_setuid(uint32_t id);
long sys_setgid(uint32_t id);
long sys_setreuid(uint32_t r, uint32_t e);
long sys_setregid(uint32_t r, uint32_t e);
long sys_setresuid(uint32_t r, uint32_t e, uint32_t s);
long sys_setresgid(uint32_t r, uint32_t e, uint32_t s);
long sys_setfsuid(uint32_t id);
long sys_setfsgid(uint32_t id);
long sys_getgroups(int n, unsigned long list);
long sys_setgroups(int n, unsigned long list);
long sys_getresid(int group, unsigned long a, unsigned long b, unsigned long c);

#endif

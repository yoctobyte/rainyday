/* Gibux: credentials and permission checks (cred.c). */
#ifndef GIBUX_CRED_H
#define GIBUX_CRED_H
#include <stdint.h>

struct inode;
struct proc;

#define NGROUPS 32
#define S_ISUID 04000
#define S_ISGID 02000
#define S_ISVTX 01000

void cred_kernel(int on);               /* bracket the kernel's own file work */
int capable(void);                      /* root (or the kernel itself) */
int in_group(uint32_t gid);
int may(struct inode *ip, int mask);    /* 4 read, 2 write, 1 search/execute */
int owner_or_root(struct inode *ip);
int may_delete(struct inode *dir, struct inode *victim);
void cred_new_inode(struct inode *dir, struct inode *ip);
void cred_exec(struct proc *p, struct inode *ip);
int may_signal(struct proc *q, int sig);

long sys_setuid(uint32_t id);
long sys_setgid(uint32_t id);
long sys_setreuid(uint32_t r, uint32_t e);
long sys_setregid(uint32_t r, uint32_t e);
long sys_setresuid(uint32_t r, uint32_t e, uint32_t s);
long sys_setresgid(uint32_t r, uint32_t e, uint32_t s);
long sys_setfsuid(uint32_t id);
long sys_setfsgid(uint32_t id);
long sys_getgroups(int n, uint64_t list);
long sys_setgroups(int n, uint64_t list);
long sys_getresid(int group, uint64_t a, uint64_t b, uint64_t c);

#endif

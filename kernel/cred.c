/* Gibux: credentials. Each process has real, effective, saved and
   filesystem user and group ids and supplementary groups, as on Linux;
   the effective user 0 (root) may do what the checks here allow it.
   Kernel work that touches files for its own purposes (procfs, ptys, the
   boot) is not checked: no process, or cred_kernel(). */
#include <stdint.h>
#include "cred.h"
#include "proc.h"
#include "fs.h"
#include "errno.h"
#include "lib/string.h"

static int kernel_depth;                /* > 0: the kernel acts for itself */

void cred_kernel(int on)
{
    kernel_depth += on ? 1 : -1;
}

static int unchecked(void)
{
    return !current || kernel_depth > 0;
}

int capable(void)
{
    return unchecked() || current->euid == 0;
}

int in_group(uint32_t gid)
{
    struct proc *p = current;
    if (p->fsgid == gid)
        return 1;
    for (int i = 0; i < p->ngroups; i++)
        if (p->groups[i] == gid)
            return 1;
    return 0;
}

/* may the current process read (4), write (2) and/or search/execute (1)
   ip? 0 or -EACCES. Root reads and writes anything, and executes what
   someone may execute (any x bit; any directory). */
int may(struct inode *ip, int mask)
{
    if (unchecked())
        return 0;
    struct proc *p = current;
    if (p->fsuid == 0) {
        if (!(mask & 1) || (ip->mode & S_IFMT) == S_IFDIR || (ip->mode & 0111))
            return 0;
        return -EACCES;
    }
    uint32_t bits;
    if (p->fsuid == ip->uid)
        bits = (ip->mode >> 6) & 7;
    else if (in_group(ip->gid))
        bits = (ip->mode >> 3) & 7;
    else
        bits = ip->mode & 7;
    return (bits & (uint32_t)mask) == (uint32_t)mask ? 0 : -EACCES;
}

/* the owner, or root (chmod, utimes with explicit times...) */
int owner_or_root(struct inode *ip)
{
    return unchecked() || current->fsuid == 0 || current->fsuid == ip->uid;
}

/* removing or renaming victim from dir: write and search on dir, and
   with the sticky bit set only the file's or directory's owner or root */
int may_delete(struct inode *dir, struct inode *victim)
{
    int r = may(dir, 3);
    if (r < 0)
        return r;
    if ((dir->mode & S_ISVTX) && !unchecked() && current->fsuid != 0 &&
        current->fsuid != dir->uid && current->fsuid != victim->uid)
        return -EPERM;
    return 0;
}

/* a new file's owner: the creator's fs ids; a set-gid directory's group */
void cred_new_inode(struct inode *dir, struct inode *ip)
{
    if (!current) {
        ip->uid = ip->gid = 0;
        return;
    }
    ip->uid = current->fsuid;
    ip->gid = current->fsgid;
    if (dir && (dir->mode & S_ISGID)) {
        ip->gid = dir->gid;
        if ((ip->mode & S_IFMT) == S_IFDIR)
            ip->mode |= S_ISGID;
    }
}

/* ---- the set*id calls ---- */

static void fs_follow(struct proc *p)
{
    p->fsuid = p->euid;
    p->fsgid = p->egid;
    procfs_owner(p);
}

/* an id a non-root caller may switch to: one of its real, effective, saved */
static int own_uid(struct proc *p, uint32_t id)
{
    return id == p->uid || id == p->euid || id == p->suid;
}

static int own_gid(struct proc *p, uint32_t id)
{
    return id == p->gid || id == p->egid || id == p->sgid;
}

#define KEEP 0xFFFFFFFFu                /* -1: leave this one */

long sys_setresuid(uint32_t r, uint32_t e, uint32_t s)
{
    struct proc *p = current;
    if (p->euid != 0 && ((r != KEEP && !own_uid(p, r)) || (e != KEEP && !own_uid(p, e)) ||
                         (s != KEEP && !own_uid(p, s))))
        return -EPERM;
    if (r != KEEP) p->uid = r;
    if (e != KEEP) p->euid = e;
    if (s != KEEP) p->suid = s;
    fs_follow(p);
    return 0;
}

long sys_setresgid(uint32_t r, uint32_t e, uint32_t s)
{
    struct proc *p = current;
    if (p->euid != 0 && ((r != KEEP && !own_gid(p, r)) || (e != KEEP && !own_gid(p, e)) ||
                         (s != KEEP && !own_gid(p, s))))
        return -EPERM;
    if (r != KEEP) p->gid = r;
    if (e != KEEP) p->egid = e;
    if (s != KEEP) p->sgid = s;
    fs_follow(p);
    return 0;
}

/* setuid: root sets all three; others only the effective one, to an id
   they hold */
long sys_setuid(uint32_t id)
{
    struct proc *p = current;
    if (p->euid == 0) {
        p->uid = p->euid = p->suid = id;
    } else if (id == p->uid || id == p->suid) {
        p->euid = id;
    } else {
        return -EPERM;
    }
    fs_follow(p);
    return 0;
}

long sys_setgid(uint32_t id)
{
    struct proc *p = current;
    if (p->euid == 0) {
        p->gid = p->egid = p->sgid = id;
    } else if (id == p->gid || id == p->sgid) {
        p->egid = id;
    } else {
        return -EPERM;
    }
    fs_follow(p);
    return 0;
}

/* setreuid: the saved id follows the effective one when the real one is
   set or the effective one becomes something other than the real one */
long sys_setreuid(uint32_t r, uint32_t e)
{
    struct proc *p = current;
    uint32_t old_r = p->uid;
    if (p->euid != 0 && ((r != KEEP && r != p->uid && r != p->euid) ||
                         (e != KEEP && !own_uid(p, e))))
        return -EPERM;
    if (r != KEEP) p->uid = r;
    if (e != KEEP) p->euid = e;
    if (r != KEEP || (e != KEEP && e != old_r))
        p->suid = p->euid;
    fs_follow(p);
    return 0;
}

long sys_setregid(uint32_t r, uint32_t e)
{
    struct proc *p = current;
    uint32_t old_r = p->gid;
    if (p->euid != 0 && ((r != KEEP && r != p->gid && r != p->egid) ||
                         (e != KEEP && !own_gid(p, e))))
        return -EPERM;
    if (r != KEEP) p->gid = r;
    if (e != KEEP) p->egid = e;
    if (r != KEEP || (e != KEEP && e != old_r))
        p->sgid = p->egid;
    fs_follow(p);
    return 0;
}

/* setfsuid/setfsgid return the old value, and change it only when allowed */
long sys_setfsuid(uint32_t id)
{
    struct proc *p = current;
    uint32_t old = p->fsuid;
    if (p->euid == 0 || own_uid(p, id) || id == p->fsuid)
        p->fsuid = id;
    return old;
}

long sys_setfsgid(uint32_t id)
{
    struct proc *p = current;
    uint32_t old = p->fsgid;
    if (p->euid == 0 || own_gid(p, id) || id == p->fsgid)
        p->fsgid = id;
    return old;
}

long sys_getgroups(int n, uint64_t list)
{
    struct proc *p = current;
    if (n == 0)
        return p->ngroups;
    if (n < p->ngroups)
        return -EINVAL;
    if (!uvm_range_ok(p, list, (uint64_t)p->ngroups * 4))
        return -EFAULT;
    memcpy((void *)list, p->groups, (size_t)p->ngroups * 4);
    return p->ngroups;
}

long sys_setgroups(int n, uint64_t list)
{
    struct proc *p = current;
    if (p->euid != 0)
        return -EPERM;
    if (n < 0 || n > NGROUPS)
        return -EINVAL;
    if (n && !uvm_range_ok(p, list, (uint64_t)n * 4))
        return -EFAULT;
    memcpy(p->groups, (void *)list, (size_t)n * 4);
    p->ngroups = n;
    return 0;
}

long sys_getresid(int group, uint64_t a, uint64_t b, uint64_t c)
{
    struct proc *p = current;
    if (!uvm_range_ok(p, a, 4) || !uvm_range_ok(p, b, 4) || !uvm_range_ok(p, c, 4))
        return -EFAULT;
    *(uint32_t *)a = group ? p->gid : p->uid;
    *(uint32_t *)b = group ? p->egid : p->euid;
    *(uint32_t *)c = group ? p->sgid : p->suid;
    return 0;
}

/* exec of a set-user-id or set-group-id program: the effective (and saved)
   id becomes the file's; otherwise the saved ids take the effective ones */
void cred_exec(struct proc *p, struct inode *ip)
{
    /* traced by someone without the power: the program runs, as the caller */
    struct proc *t = p->tracer ? proc_find(p->tracer) : 0;
    int plain = t && t->euid != 0;
    if ((ip->mode & S_ISUID) && !plain)
        p->euid = ip->uid;
    if ((ip->mode & S_ISGID) && (ip->mode & 010) && !plain)
        p->egid = ip->gid;
    p->suid = p->euid;
    p->sgid = p->egid;
    fs_follow(p);
}

/* may the current process signal q? root, or a real or effective id of the
   sender matching q's real or saved one; SIGCONT within the session */
int may_signal(struct proc *q, int sig)
{
    struct proc *p = current;
    if (unchecked() || p->euid == 0)
        return 1;
    if (p->euid == q->uid || p->euid == q->suid || p->uid == q->uid || p->uid == q->suid)
        return 1;
    return sig == SIGCONT && p->sid == q->sid;
}

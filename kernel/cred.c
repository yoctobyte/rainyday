/* Rainyday: credentials. Each process has real, effective, saved and
   filesystem user and group ids and supplementary groups, as on Linux;
   the effective user 0 (root) may do what the checks here allow it.
   Kernel work that touches files for its own purposes (procfs, ptys, the
   boot) is not checked: no process, or cred_kernel(). */
#include <stdint.h>
#include "endian.h"
#include "cred.h"
#include "landlock.h"
#include "proc.h"
#include "ns.h"
#include "fs.h"
#include "errno.h"
#include "kmalloc.h"
#include "lib/string.h"
#include "uaccess.h"

static int kernel_depth;                /* > 0: the kernel acts for itself */

void cred_kernel(int on)
{
    kernel_depth += on ? 1 : -1;
}

int cred_is_kernel(void)
{
    return kernel_depth > 0;
}

static int unchecked(void)
{
    return !current || kernel_depth > 0;
}

/* in a sandbox-only user namespace (0209, ns.c) the sets are full, as
   Linux gives them in a new user namespace, and count for nothing: as
   Linux's capable() in a namespace that is not the first. What the
   sandbox may do it does without them (its maps, chroot) */
int has_cap(struct proc *p, int cap)
{
    return cap >= 0 && cap <= CAP_LAST_CAP && (p->cap_eff & CAPBIT(cap)) != 0 && !userns_sandboxed(p);
}

/* a capability for what touches only p's own sets (the bounding set,
   securebits): in a sandbox namespace too, as Linux's ns_capable there */
static int own_cap(struct proc *p, int cap)
{
    return has_cap(p, cap) || (userns_sandboxed(p) && (p->cap_eff & CAPBIT(cap)));
}

/* the permitted set that counts (0 in a sandbox namespace): for comparisons */
uint64_t cred_real_perm(struct proc *p)
{
    return userns_sandboxed(p) ? 0 : p->cap_perm;
}

int capable(int cap)
{
    return unchecked() || has_cap(current, cap);
}

void cred_init(struct proc *p)
{
    p->cap_eff = p->cap_perm = p->cap_bset = CAP_FULL;
    p->cap_inh = p->cap_amb = 0;
    p->securebits = 0;
}

void cred_fork(struct proc *c, struct proc *p)
{
    c->cap_eff = p->cap_eff;
    c->cap_perm = p->cap_perm;
    c->cap_inh = p->cap_inh;
    c->cap_bset = p->cap_bset;
    c->cap_amb = p->cap_amb;
    c->securebits = p->securebits;
}

#define SECBIT_NOROOT                 0x01
#define SECBIT_NO_SETUID_FIXUP        0x04
#define SECBIT_KEEP_CAPS              0x10
#define SECBIT_NO_CAP_AMBIENT_RAISE   0x40
#define SECURE_ALL_BITS               0x55
#define SECURE_ALL_LOCKS              0xAA

/* the capabilities that come and go with fsuid 0 */
#define CAP_FS_MASK (CAPBIT(CAP_CHOWN) | CAPBIT(CAP_DAC_OVERRIDE) | CAPBIT(CAP_DAC_READ_SEARCH) | \
                     CAPBIT(CAP_FOWNER) | CAPBIT(CAP_FSETID) | CAPBIT(CAP_LINUX_IMMUTABLE) | \
                     CAPBIT(CAP_MKNOD) | CAPBIT(CAP_MAC_OVERRIDE))

/* the user ids changed (old ones given): root's capabilities follow, as
   on Linux. Leaving uid 0 behind everywhere drops them (but with
   KEEP_CAPS the permitted ones); effective 0 has the permitted ones
   effective; fsuid 0 the filesystem ones. */
static void cap_fix_setuid(struct proc *p, uint32_t ruid, uint32_t euid, uint32_t suid, uint32_t fsuid)
{
    if (p->securebits & SECBIT_NO_SETUID_FIXUP)
        return;
    if ((ruid == 0 || euid == 0 || suid == 0) && p->uid != 0 && p->euid != 0 && p->suid != 0) {
        if (!(p->securebits & SECBIT_KEEP_CAPS))
            p->cap_perm = p->cap_eff = 0;
        p->cap_amb = 0;
    }
    if (euid == 0 && p->euid != 0)
        p->cap_eff = 0;
    if (euid != 0 && p->euid == 0)
        p->cap_eff = p->cap_perm;
    if (fsuid == 0 && p->fsuid != 0)
        p->cap_eff &= ~CAP_FS_MASK;
    if (fsuid != 0 && p->fsuid == 0)
        p->cap_eff |= p->cap_perm & CAP_FS_MASK;
}

/* supplementary groups: an array with a count in front, shared by a
   fork's child until either sets its own (setgroups makes a new one) */
struct gset {
    int refs;
    int pad;
    uint32_t g[];
};
#define GSET(a) ((struct gset *)((char *)(a) - __builtin_offsetof(struct gset, g)))

uint32_t *groups_new(int n)
{
    struct gset *s = kmalloc(sizeof *s + (size_t)(n ? n : 1) * 4);
    if (!s)
        return 0;
    s->refs = 1;
    return s->g;
}

void groups_hold(uint32_t *g)
{
    if (g)
        __atomic_add_fetch(&GSET(g)->refs, 1, __ATOMIC_RELAXED);
}

void groups_drop(uint32_t *g)
{
    if (g && __atomic_sub_fetch(&GSET(g)->refs, 1, __ATOMIC_ACQ_REL) == 0)
        kfree(GSET(g));
}

void groups_install(struct proc *p, uint32_t *g, int n)
{
    uint32_t *old = p->groups;
    p->groups = n ? g : 0;
    p->ngroups = n;
    if (!n)
        groups_drop(g);
    groups_drop(old);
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
    int dir = (ip->mode & S_IFMT) == S_IFDIR;
    if (has_cap(p, CAP_DAC_OVERRIDE) && (!(mask & 1) || dir || (ip->mode & 0111)))
        return 0;
    if (has_cap(p, CAP_DAC_READ_SEARCH) && !(mask & 2) && (!(mask & 1) || dir))
        return 0;
    uint32_t bits;
    int r;
    if (p->fsuid == ip->uid)
        bits = (ip->mode >> 6) & 7;
    else if ((r = acl_permission(ip, mask)) != -EAGAIN)
        return r;
    else if (in_group(ip->gid))
        bits = (ip->mode >> 3) & 7;
    else
        bits = ip->mode & 7;
    if (procfs_net_sysctl(ip) && has_cap(p, CAP_NET_ADMIN))
        bits = (ip->mode >> 6) & 7;
    if ((bits & (uint32_t)mask) == (uint32_t)mask)
        return 0;
    return procfs_own_fd_dir(ip) ? 0 : -EACCES;
}

/* the owner, or root (chmod, utimes with explicit times...) */
int owner_or_root(struct inode *ip)
{
    return unchecked() || current->fsuid == ip->uid || has_cap(current, CAP_FOWNER);
}

/* removing or renaming victim from dir: write and search on dir, and
   with the sticky bit set only the file's or directory's owner or root */
int may_delete(struct inode *dir, struct inode *victim)
{
    int r = may(dir, 3);
    if (r < 0)
        return r;
    if ((dir->mode & S_ISVTX) && !unchecked() && !has_cap(current, CAP_FOWNER) &&
        current->fsuid != dir->uid && current->fsuid != victim->uid)
        return -EPERM;
    return 0;
}

/* a new file's owner: the creator's fs ids; a set-gid directory's group,
   and a set-gid file made there by one not in that group is not set-gid
   (with group execute: as Linux's mode_strip_sgid) */
void cred_new_inode(struct inode *dir, struct inode *ip)
{
    if (unchecked()) {                  /* the kernel's own files: root's */
        ip->uid = ip->gid = 0;
        return;
    }
    ip->uid = current->fsuid;
    ip->gid = current->fsgid;
    if (dir && (dir->mode & S_ISGID)) {
        ip->gid = dir->gid;
        if ((ip->mode & S_IFMT) == S_IFDIR)
            ip->mode |= S_ISGID;
        else if ((ip->mode & (S_ISGID | 010)) == (S_ISGID | 010) && !in_group(dir->gid) &&
                 !has_cap(current, CAP_FSETID))
            ip->mode &= ~(uint32_t)S_ISGID;
    }
}

/* /proc/sys/fs/protected_hardlinks, protected_symlinks: on, as Linux's
   defaults; protected_fifos, protected_regular: 1, as systemd sets them */
int protected_hardlinks = 1, protected_symlinks = 1, protected_fifos = 1, protected_regular = 1;

/* a hard link to ip: its owner (or CAP_FOWNER) may; others only to a
   regular file, not set-id, they may read and write (EPERM) */
int may_hardlink(struct inode *ip)
{
    if (!protected_hardlinks || owner_or_root(ip))
        return 0;
    if ((ip->mode & S_IFMT) == S_IFREG && !(ip->mode & S_ISUID) &&
        (ip->mode & (S_ISGID | 010)) != (S_ISGID | 010) && may(ip, 6) == 0)
        return 0;
    return -EPERM;
}

/* following link, which is in dir: in a sticky world-writable directory
   only the link's owner, or a link owned by the directory's owner, is
   followed (EACCES; root too) */
int may_follow_link(struct inode *dir, struct inode *link)
{
    if (!protected_symlinks || unchecked() || current->fsuid == link->uid)
        return 0;
    if ((dir->mode & (S_ISVTX | 02)) != (S_ISVTX | 02) || dir->uid == link->uid)
        return 0;
    return -EACCES;
}

/* O_CREAT without O_EXCL finding ip, an existing FIFO or regular file, in
   dir: in a sticky directory, a file neither the caller's nor the
   directory owner's is not opened (EACCES; root too). Level 1: when the
   directory is world-writable; 2: group-writable too. As Linux's
   may_create_in_sticky: a /tmp file planted under a name a program will
   create is not taken for its own */
int may_create_in_sticky(struct inode *dir, struct inode *ip)
{
    uint32_t type = ip->mode & S_IFMT;
    int level = type == S_IFIFO ? protected_fifos : type == S_IFREG ? protected_regular : 0;
    if (!level || !(dir->mode & S_ISVTX) || dir->uid == ip->uid || current->fsuid == ip->uid)
        return 0;
    if ((dir->mode & 02) || (level >= 2 && (dir->mode & 020)))
        return -EACCES;
    return 0;
}

/* ---- the set*id calls ---- */

/* the filesystem ids follow the effective ones; a group id that changes
   them makes the process undumpable, as any id change does (Linux's
   commit_creds): no one attaches to what it was or may still hold */
static void fs_follow(struct proc *p)
{
    if (p->fsgid != p->egid)
        p->dumpable = 0;
    p->fsuid = p->euid;
    p->fsgid = p->egid;
    procfs_owner(p);
}

#define OLD_IDS uint32_t o_r = p->uid, o_e = p->euid, o_s = p->suid, o_fs = p->fsuid
#define FIX_CAPS() do { \
        if (p->euid != o_e || p->euid != o_fs) \
            p->dumpable = 0; \
        p->fsuid = p->euid; \
        cap_fix_setuid(p, o_r, o_e, o_s, o_fs); \
        procfs_owner(p); \
    } while (0)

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

/* an id given (not -1) that p's user namespace does not map: EINVAL */
#define UNMAPPED(gid, x) ((x) != KEEP && !userns_id_mapped(p, gid, x))

long sys_setresuid(uint32_t r, uint32_t e, uint32_t s)
{
    struct proc *p = current;
    if (UNMAPPED(0, r) || UNMAPPED(0, e) || UNMAPPED(0, s))
        return -EINVAL;
    if (!has_cap(p, CAP_SETUID) && ((r != KEEP && !own_uid(p, r)) || (e != KEEP && !own_uid(p, e)) ||
                                    (s != KEEP && !own_uid(p, s))))
        return -EPERM;
    OLD_IDS;
    if (r != KEEP) p->uid = r;
    if (e != KEEP) p->euid = e;
    if (s != KEEP) p->suid = s;
    FIX_CAPS();
    fs_follow(p);
    return 0;
}

long sys_setresgid(uint32_t r, uint32_t e, uint32_t s)
{
    struct proc *p = current;
    if (UNMAPPED(1, r) || UNMAPPED(1, e) || UNMAPPED(1, s))
        return -EINVAL;
    if (!has_cap(p, CAP_SETGID) && ((r != KEEP && !own_gid(p, r)) || (e != KEEP && !own_gid(p, e)) ||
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
    if (!userns_id_mapped(p, 0, id))
        return -EINVAL;
    OLD_IDS;
    if (has_cap(p, CAP_SETUID)) {
        p->uid = p->euid = p->suid = id;
    } else if (id == p->uid || id == p->suid) {
        p->euid = id;
    } else {
        return -EPERM;
    }
    FIX_CAPS();
    fs_follow(p);
    return 0;
}

long sys_setgid(uint32_t id)
{
    struct proc *p = current;
    if (!userns_id_mapped(p, 1, id))
        return -EINVAL;
    if (has_cap(p, CAP_SETGID)) {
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
    if (UNMAPPED(0, r) || UNMAPPED(0, e))
        return -EINVAL;
    uint32_t old_r = p->uid;
    if (!has_cap(p, CAP_SETUID) && ((r != KEEP && r != p->uid && r != p->euid) ||
                                    (e != KEEP && !own_uid(p, e))))
        return -EPERM;
    OLD_IDS;
    if (r != KEEP) p->uid = r;
    if (e != KEEP) p->euid = e;
    if (r != KEEP || (e != KEEP && e != old_r))
        p->suid = p->euid;
    FIX_CAPS();
    fs_follow(p);
    return 0;
}

long sys_setregid(uint32_t r, uint32_t e)
{
    struct proc *p = current;
    if (UNMAPPED(1, r) || UNMAPPED(1, e))
        return -EINVAL;
    uint32_t old_r = p->gid;
    if (!has_cap(p, CAP_SETGID) && ((r != KEEP && r != p->gid && r != p->egid) ||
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
    if (id == 0xFFFFFFFFu || !userns_id_mapped(p, 0, id))
        return old;                     /* (-1: no id; asks for the old one, as Linux; unmapped: unchanged) */
    if (has_cap(p, CAP_SETUID) || own_uid(p, id) || id == p->fsuid) {
        OLD_IDS;
        if (id != p->fsuid)
            p->dumpable = 0;
        p->fsuid = id;
        if (!(p->securebits & SECBIT_NO_SETUID_FIXUP)) {
            if (o_fs == 0 && id != 0)
                p->cap_eff &= ~CAP_FS_MASK;
            if (o_fs != 0 && id == 0)
                p->cap_eff |= p->cap_perm & CAP_FS_MASK;
        }
        (void)o_r, (void)o_e, (void)o_s;
        procfs_owner(p);
    }
    return old;
}

long sys_setfsgid(uint32_t id)
{
    struct proc *p = current;
    uint32_t old = p->fsgid;
    if (id == 0xFFFFFFFFu || !userns_id_mapped(p, 1, id))
        return old;
    if (has_cap(p, CAP_SETGID) || own_gid(p, id) || id == p->fsgid) {
        if (id != p->fsgid)
            p->dumpable = 0;
        p->fsgid = id;
        procfs_owner(p);
    }
    return old;
}

long sys_getgroups(int n, unsigned long list)
{
    struct proc *p = current;
    if (n == 0)
        return p->ngroups;
    if (n < p->ngroups)
        return -EINVAL;
    int ng = p->ngroups;
    uint32_t *g = kmalloc((size_t)(ng ? ng : 1) * 4);
    if (!g)
        return -ENOMEM;
    for (int i = 0; i < ng; i++)
        g[i] = userns_show(1, p->groups[i]);
    long r = copy_to_user(list, g, (uint64_t)ng * 4) ? -EFAULT : ng;
    kfree(g);
    return r;
}

long sys_setgroups(int n, unsigned long list)
{
    struct proc *p = current;
    if (!has_cap(p, CAP_SETGID) || !userns_may_setgroups(p))
        return -EPERM;
    if (n < 0 || n > NGROUPS)
        return -EINVAL;
    uint32_t *g = groups_new(n);        /* (all or nothing) */
    if (!g)
        return -ENOMEM;
    if (copy_from_user(g, list, (uint64_t)n * 4)) {
        groups_drop(g);
        return -EFAULT;
    }
    for (int i = 0; i < n; i++)
        if (!userns_id_mapped(p, 1, g[i])) {
            groups_drop(g);
            return -EINVAL;
        }
    groups_install(p, g, n);
    return 0;
}

long sys_getresid(int group, unsigned long a, unsigned long b, unsigned long c)
{
    struct proc *p = current;
    uint32_t r = userns_show(group, group ? p->gid : p->uid), e = userns_show(group, group ? p->egid : p->euid),
             sv = userns_show(group, group ? p->sgid : p->suid);
    if (put_user(r, a) || put_user(e, b) || put_user(sv, c))
        return -EFAULT;
    return 0;
}

/* exec of a set-user-id or set-group-id program: the effective (and saved)
   id becomes the file's; otherwise the saved ids take the effective ones.
   The capabilities, as Linux's for a file without file capabilities: a
   program run as root (real or effective) gets the bounding set, and has
   it effective if root is the effective user; anyone else keeps only the
   ambient ones. */
/* a program's file capabilities (security.capability, version 1, 2 or 3
   with root id 0): its permitted and inheritable sets and the effective
   bit; 0: it has none */
static int file_caps(struct inode *ip, uint64_t *fp, uint64_t *fi, int *fe)
{
    uint32_t v[6];
    long n = xattr_get_kernel(ip, "security.capability", v, sizeof v);
    for (long i = 0; i < n / 4; i++)
        v[i] = to_le32(v[i]);
    uint32_t rev = n >= 4 ? v[0] & 0xFF000000u : 0;
    if (rev == 0x01000000u && n == 12) {
        *fp = v[1];
        *fi = v[2];
    } else if ((rev == 0x02000000u && n == 20) || (rev == 0x03000000u && n == 24 && v[5] == 0)) {
        *fp = v[1] | (uint64_t)v[3] << 32;
        *fi = v[2] | (uint64_t)v[4] << 32;
    } else {
        return 0;
    }
    *fp &= CAP_FULL;
    *fi &= CAP_FULL;
    *fe = v[0] & 1;
    return 1;
}

/* before exec's point of no return: a program whose capabilities are
   effective must get all of its permitted ones (the bounding set and the
   inheritable one may withhold some), or it does not run (EPERM) */
int cred_exec_check(struct proc *p, struct inode *ip, int nosuid)
{
    uint64_t fp, fi;
    int fe;
    if (nosuid || !file_caps(ip, &fp, &fi, &fe) || !fe)
        return 0;
    uint64_t got = (p->cap_bset & fp) | (p->cap_inh & fi);
    return (fp & ~got) ? -EPERM : 0;
}

/* before exec loads the program: whether it runs with ids or capabilities
   the caller lacks (set-user-id, set-group-id, file capabilities that add
   to the permitted set), as cred_exec will find; Linux's per_clear. The
   personality(2) flags that weaken it (ADDR_NO_RANDOMIZE and the like)
   are then not inherited. */
int cred_exec_gains(struct proc *p, struct inode *ip, int nosuid)
{
    struct proc *t = p->tracer ? proc_find(p->tracer) : 0;
    if (nosuid || (t && !has_cap(t, CAP_SYS_PTRACE)) || p->no_new_privs)
        return 0;                       /* (it runs as the caller: nothing gained) */
    if ((ip->mode & S_ISUID) || ((ip->mode & S_ISGID) && (ip->mode & 010)))
        return 1;
    uint64_t fp, fi;
    int fe;
    return file_caps(ip, &fp, &fi, &fe) && (((p->cap_bset & fp) | (p->cap_inh & fi)) & ~p->cap_perm);
}

/* exec's new credentials, as Linux's cap_bprm_creds_from_file has them:
   set-user-id and set-group-id; the permitted set from the program's
   file capabilities, (bounding & fP) | (inheritable & fI), and all of the
   bounding and inheritable sets for root (not for a set-user-id-root
   program with file capabilities run by someone else); the ambient set
   kept unless the program is set-id or has file capabilities, and added;
   effective: all of permitted when the file's effective bit is set or
   the effective user is root, else the ambient set. Returns whether the
   exec is secure (AT_SECURE). nosuid: the program's mount ignores its
   set-id bits and file capabilities. */
int cred_exec(struct proc *p, struct inode *ip, int nosuid)
{
    /* traced by someone without the power, or no new privileges: the
       program runs as the caller, with nothing gained */
    struct proc *t = p->tracer ? proc_find(p->tracer) : 0;
    int plain = (t && !has_cap(t, CAP_SYS_PTRACE)) || p->no_new_privs;
    uint64_t old_perm = p->cap_perm;
    if ((ip->mode & S_ISUID) && !plain && !nosuid)
        p->euid = ip->uid;
    if ((ip->mode & S_ISGID) && (ip->mode & 010) && !plain && !nosuid)
        p->egid = ip->gid;
    int setid = p->euid != p->uid || p->egid != p->gid;
    uint64_t fp = 0, fi = 0;
    int fe = 0;
    int fcaps = !nosuid && file_caps(ip, &fp, &fi, &fe);
    uint64_t perm = fcaps ? (p->cap_bset & fp) | (p->cap_inh & fi) : 0;
    int effective = fcaps && fe;
    if (!(p->securebits & SECBIT_NOROOT) && !(fcaps && p->euid == 0 && p->uid != 0)) {
        if (p->euid == 0 || p->uid == 0)
            perm = p->cap_bset | p->cap_inh;
        if (p->euid == 0)
            effective = 1;
    }
    if (plain && (perm & ~old_perm))
        perm &= old_perm;
    if (fcaps || setid)
        p->cap_amb = 0;
    p->cap_perm = perm | p->cap_amb;
    p->cap_eff = effective ? p->cap_perm : p->cap_amb;
    p->securebits &= ~(uint32_t)SECBIT_KEEP_CAPS;
    proc_leader(p)->execed = 1;
    int gained = (p->cap_perm & ~old_perm) != 0;
    if (setid || gained)
        p->pdeathsig = 0, p->dumpable = 0;
    else
        p->dumpable = 1;                /* (do_exec: not one its user may run and not read) */
    p->suid = p->euid;
    p->sgid = p->egid;
    fs_follow(p);
    /* secure, as Linux judges it: the ids changed, or a process whose real
       user is not root has capabilities beyond its ambient ones */
    return setid || (p->uid != 0 && (effective || (p->cap_perm & ~p->cap_amb) != 0));
}

/* ---- capget, capset, and prctl's capability options ---- */

#define CAP_V1 0x19980330
#define CAP_V2 0x20071026
#define CAP_V3 0x20080522

struct cap_header { uint32_t version; int pid; };
struct cap_data { uint32_t effective, permitted, inheritable; };

/* the header's version (h: its copy): how many data words (1 or 2), or
   -EINVAL having told the caller the one to use */
static int cap_words(const struct cap_header *h, unsigned long uhdr)
{
    if (h->version == CAP_V1)
        return 1;
    if (h->version == CAP_V2 || h->version == CAP_V3)
        return 2;
    uint32_t v = CAP_V3;
    if (put_user(v, uhdr))
        return -EFAULT;
    return -EINVAL;
}

long sys_capget(unsigned long hdr, unsigned long data)
{
    struct proc *me = current;
    struct cap_header h;
    if (copy_from_user(&h, hdr, sizeof h))
        return -EFAULT;
    int n = cap_words(&h, hdr);
    if (n == -EFAULT)
        return n;
    if (n < 0)
        return data ? n : 0;            /* a query for the version */
    int pid = h.pid;
    if (pid < 0)
        return -EINVAL;
    struct proc *q = pid ? proc_find_user(pid) : me;
    if (!q || q->state == P_UNUSED || q->state == P_EMBRYO)
        return -ESRCH;
    if (!data)
        return 0;
    struct cap_data d[2];               /* (q's, taken before the copy out) */
    for (int i = 0; i < n; i++) {
        d[i].effective = (uint32_t)(q->cap_eff >> (32 * i));
        d[i].permitted = (uint32_t)(q->cap_perm >> (32 * i));
        d[i].inheritable = (uint32_t)(q->cap_inh >> (32 * i));
    }
    return copy_to_user(data, d, (uint64_t)n * sizeof *d);
}

static int subset(uint64_t a, uint64_t b)
{
    return (a & ~b) == 0;
}

long sys_capset(unsigned long hdr, unsigned long data)
{
    struct proc *p = current;
    struct cap_header h;
    if (copy_from_user(&h, hdr, sizeof h))
        return -EFAULT;
    int n = cap_words(&h, hdr);
    if (n < 0)
        return n;
    int pid = h.pid;
    if (pid != 0 && pid != pid_vnr(p->pid) && pid != pid_vnr(p->tgid))
        return -EPERM;
    struct cap_data d[2];
    if (copy_from_user(d, data, (uint64_t)n * sizeof *d))
        return -EFAULT;
    uint64_t eff = 0, perm = 0, inh = 0;
    for (int i = 0; i < n; i++) {
        eff |= (uint64_t)d[i].effective << (32 * i);
        perm |= (uint64_t)d[i].permitted << (32 * i);
        inh |= (uint64_t)d[i].inheritable << (32 * i);
    }
    eff &= CAP_FULL, perm &= CAP_FULL, inh &= CAP_FULL;
    if (!has_cap(p, CAP_SETPCAP) && !subset(inh, p->cap_inh | p->cap_perm))
        return -EPERM;
    if (!subset(inh, p->cap_inh | p->cap_bset))
        return -EPERM;
    if (!subset(perm, p->cap_perm) || !subset(eff, perm))
        return -EPERM;
    p->cap_eff = eff;
    p->cap_perm = perm;
    p->cap_inh = inh;
    p->cap_amb &= perm & inh;
    return 0;
}

#define PR_GET_KEEPCAPS    7
#define PR_SET_KEEPCAPS    8
#define PR_CAPBSET_READ    23
#define PR_CAPBSET_DROP    24
#define PR_GET_SECUREBITS  27
#define PR_SET_SECUREBITS  28
#define PR_CAP_AMBIENT     47

/* prctl's capability options; -ENOSYS for any other */
long cap_prctl(int option, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    struct proc *p = current;
    switch (option) {
    case PR_CAPBSET_READ:
        if (a2 > CAP_LAST_CAP)
            return -EINVAL;
        return (p->cap_bset >> a2) & 1;
    case PR_CAPBSET_DROP:
        if (!own_cap(p, CAP_SETPCAP))
            return -EPERM;
        if (a2 > CAP_LAST_CAP)
            return -EINVAL;
        p->cap_bset &= ~CAPBIT(a2);
        return 0;
    case PR_GET_KEEPCAPS:
        return (p->securebits & SECBIT_KEEP_CAPS) != 0;
    case PR_SET_KEEPCAPS:
        if (a2 > 1)
            return -EINVAL;
        if (p->securebits & (SECBIT_KEEP_CAPS << 1))
            return -EPERM;
        if (a2)
            p->securebits |= SECBIT_KEEP_CAPS;
        else
            p->securebits &= ~(uint32_t)SECBIT_KEEP_CAPS;
        return 0;
    case PR_GET_SECUREBITS:
        return p->securebits;
    case PR_SET_SECUREBITS: {
        uint32_t want = (uint32_t)a2, locked = (p->securebits & SECURE_ALL_LOCKS) >> 1;
        if (want & ~(uint32_t)(SECURE_ALL_BITS | SECURE_ALL_LOCKS))
            return -EINVAL;
        if (((want ^ p->securebits) & locked) || (p->securebits & ~want & SECURE_ALL_LOCKS) ||
            !own_cap(p, CAP_SETPCAP))
            return -EPERM;
        p->securebits = want;
        return 0;
    }
    case PR_CAP_AMBIENT:
        if (a2 == 4) {                  /* CLEAR_ALL */
            if (a3 || a4 || a5)
                return -EINVAL;
            p->cap_amb = 0;
            return 0;
        }
        if (a4 || a5 || a3 > CAP_LAST_CAP)
            return -EINVAL;
        switch (a2) {
        case 1:                         /* IS_SET */
            return (p->cap_amb >> a3) & 1;
        case 2:                         /* RAISE: permitted and inheritable both */
            if (!(p->cap_perm & p->cap_inh & CAPBIT(a3)) ||
                (p->securebits & SECBIT_NO_CAP_AMBIENT_RAISE))
                return -EPERM;
            p->cap_amb |= CAPBIT(a3);
            return 0;
        case 3:                         /* LOWER */
            p->cap_amb &= ~CAPBIT(a3);
            return 0;
        }
        return -EINVAL;
    }
    return -ENOSYS;
}

/* may the current process signal q? a thread of its own process (Linux's
   same_thread_group: whatever either's credentials, which are per thread),
   root, or a real or effective id of the sender matching q's real or saved
   one; SIGCONT within the session */
int may_signal(struct proc *q, int sig)
{
    struct proc *p = current;
    if (landlock_scope_signal(q) < 0)
        return 0;                       /* (Landlock's signal scope, ABI 6: before any privilege) */
    if (p->tgid == q->tgid || unchecked() || has_cap(p, CAP_KILL))
        return 1;
    if (p->euid == q->uid || p->euid == q->suid || p->uid == q->uid || p->uid == q->suid)
        return 1;
    return sig == SIGCONT && p->sid == q->sid;
}

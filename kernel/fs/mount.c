/* Rainyday: the mount table; mount, umount, chroot, sync, statfs.
   The kernel starts on a RAM filesystem (rootfs), the root mount, with
   devtmpfs on /dev, devpts on /dev/pts and proc on /proc, each a RAM
   filesystem of its own. tmpfs makes a new one; ext2 mounts the one disk.
   Any of them can be moved (MS_MOVE), also onto "/", which is how an
   initramfs hands over to a disk (switch_root) and how root= boots from
   one.

   A mount is a filesystem's root shown at a place in another mount: its
   parent and its mount point there. A place in the tree is a path, a
   mount and an inode seen through it (fs.h): walking into a mount point
   goes to the root of what is mounted on it, the topmost when there are
   several; ".." from a mount's root goes to its mount point first. */
#include "../cgroup.h"
#include <stdint.h>
#include "../fs.h"
#include "overlay.h"
#include "../bpfdev.h"
#include "../fuse.h"
#include "autofs.h"
#include "../proc.h"
#include "../cred.h"
#include "../landlock.h"
#include "../ns.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../dev/blk.h"
#include "../mm.h"
#include "../panic.h"
#include "../ns.h"
#include "../uaccess.h"

#define MS_RDONLY      1
#define MS_NOSUID      2
#define MS_NODEV       4
#define MS_NOEXEC      8
#define MS_REMOUNT     32
#define MS_NOSYMFOLLOW 256
#define MS_NOATIME     1024
#define MS_NODIRATIME  2048
#define MS_BIND        4096
#define MS_MOVE        8192
#define MS_REC         16384
#define MS_UNBINDABLE  (1 << 17)
#define MS_PRIVATE     (1 << 18)
#define MS_SLAVE       (1 << 19)
#define MS_SHARED      (1 << 20)
#define MS_RELATIME    (1 << 21)
#define MS_STRICTATIME (1 << 24)
#define MS_PROPAGATION (MS_UNBINDABLE | MS_PRIVATE | MS_SLAVE | MS_SHARED)
#define MNT_ATIME      (MNT_NOATIME | MNT_NODIRATIME | MNT_RELATIME)
#define MNT_FORCE  1
#define MNT_DETACH 2

struct ext2_fs;
int ext2_mount(struct blkdev *d, int readonly, struct ext2_fs **out, struct inode **root);
int ext2_umount(struct ext2_fs *fs, int force);
const char *ext2_kind(struct ext2_fs *fs);
int ext2_readonly(struct ext2_fs *fs);
int ext2_set_rw(struct ext2_fs *fs, int rw);
int ext2_set_discard(struct ext2_fs *fs, int on);
int ext2_discard(struct ext2_fs *fs);
void ext2_discard_commit_all(void);
void uvm_flush_mapped(void);
struct blkdev *ext2_bdev(struct ext2_fs *fs);
struct inode *ext2_root(struct ext2_fs *fs);
int ext2_statfs(struct ext2_fs *fs, uint64_t *bsize, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                uint64_t *ffree);

enum { K_EXT2 = 1, K_PROC, K_DEVTMPFS, K_DEVPTS, K_TMPFS, K_SYSFS, K_MQUEUE, K_ROOTFS, K_FUSE, K_CGROUP,
       K_AUTOFS, K_NSFS, K_OVERLAY };

static const struct {
    const char *name;
    int kind;
    int64_t magic;
} types[] = {
    { "ext2", K_EXT2, 0xEF53 }, { "ext3", K_EXT2, 0xEF53 }, { "ext4", K_EXT2, 0xEF53 },
    { "proc", K_PROC, 0x9FA0 }, { "devtmpfs", K_DEVTMPFS, 0x01021994 },
    { "devpts", K_DEVPTS, 0x1CD1 }, { "tmpfs", K_TMPFS, 0x01021994 },
    { "ramfs", K_TMPFS, 0x858458F6 }, { "sysfs", K_SYSFS, 0x62656572 },
    { "mqueue", K_MQUEUE, 0x19800202 }, { "rootfs", K_ROOTFS, 0x01021994 },
    { "fuse", K_FUSE, 0x65735546 }, { "fuseblk", K_FUSE, 0x65735546 },
    { "cgroup2", K_CGROUP, 0x63677270 }, { "autofs", K_AUTOFS, 0x0187 },
    { "overlay", K_OVERLAY, 0x794c7630 },
    { "nsfs", K_NSFS, 0x6e736673 },     /* a namespace's file bound somewhere (ip netns add): only by bind() */
};
#define NTYPES (sizeof types / sizeof types[0])

struct mount {
    struct mount *next;                 /* every mount, in no order */
    int id;
    uint64_t seq;                       /* mount order, for /proc/mounts */
    struct mount *parent;               /* the mount it is on; itself: the root mount */
    struct inode *where;                /* its mount point, in parent */
    struct inode *root;                 /* what it shows */
    int type;                           /* index into types[] */
    int flags;                          /* MNT_*: this mount's, not the filesystem's */
    struct ns *ns;                      /* the mount namespace it is in */
    struct mount *copy;                 /* (while a namespace is copied: its copy) */
    int group;                          /* its peer group (0: not shared; ticket 0078) */
    int master;                         /* the peer group it is a slave of (0: none) */
    int unbindable;                     /* MS_UNBINDABLE: no bind of it */
    int holds;                          /* open files, programs run from it, fspick's descriptors */
    uint8_t dead;                       /* unmounted: on dead_mounts until nothing names it */
    uint8_t rooted;                     /* root is pinned (a RAM directory may be removed under a bind of it) */
    char src[64];
};

static struct mount *mounts;            /* all of them, in every namespace */
static struct mount *dead_mounts;
static struct mount *rootmnt;           /* rootfs: the RAM filesystem the kernel started on */
static uint64_t next_seq = 1;
static int next_id = 1;

/* the kernel's own filesystems: they exist from boot, mounted or not */
static struct inode *devroot, *ptsroot, *procroot, *sysroot;

struct inode *mount_devroot(void)  { return devroot; }
static struct mount *mount_of_root(struct inode *root);
struct mount *mount_dev(void)      { return mount_of_root(devroot); }
struct inode *mount_ptsroot(void)  { return ptsroot; }
struct inode *mount_procroot(void) { return procroot; }
struct inode *mount_sysroot(void)  { return sysroot; }

/* the caller's mount namespace, and the mount at the bottom of it */
static struct ns *cur_ns(void)
{
    return ns_of(current, NS_MNT);
}

static struct mount *ns_root(void)
{
    struct mount *r = cur_ns()->mnt.root;
    return r ? r : rootmnt;
}

int mount_flags(struct mount *m)
{
    return m ? m->flags : 0;
}

int mount_writable(struct path p)
{
    struct mount *m = p.mnt ? p.mnt : mount_find(p.ip);
    return m && (m->flags & MNT_RDONLY) ? -EROFS : 0;
}

/* mount(2)'s flags as a mount's (relatime unless told otherwise) */
static int mnt_flags(uint64_t ms)
{
    int f = 0;
    if (ms & MS_RDONLY)
        f |= MNT_RDONLY;
    if (ms & MS_NOSUID)
        f |= MNT_NOSUID;
    if (ms & MS_NODEV)
        f |= MNT_NODEV;
    if (ms & MS_NOEXEC)
        f |= MNT_NOEXEC;
    if (ms & MS_NOATIME)
        f |= MNT_NOATIME;
    if (ms & MS_NODIRATIME)
        f |= MNT_NODIRATIME;
    if (ms & MS_NOSYMFOLLOW)
        f |= MNT_NOSYMFOLLOW;
    if (!(ms & (MS_NOATIME | MS_STRICTATIME)))
        f |= MNT_RELATIME;
    return f;
}

static int type_of(const char *name)
{
    for (unsigned i = 0; i < NTYPES; i++)
        if (strcmp(types[i].name, name) == 0)
            return (int)i;
    /* "fuse.fuse2fs", "fuseblk.ntfs": the server's own name after the dot */
    if (strncmp(name, "fuseblk.", 8) == 0)
        return type_of("fuseblk");
    if (strncmp(name, "fuse.", 5) == 0)
        return type_of("fuse");
    return -1;
}

/* ---- crossing mounts ---- */

/* the mount most recently put at (m, ip), or 0 */
struct mount *mount_on(struct mount *m, struct inode *ip)
{
    struct mount *top = 0;
    if (!m || !ip->mountpoint)
        return 0;
    for (struct mount *c = mounts; c; c = c->next)
        if (c != m && c->parent == m && c->where == ip && (!top || c->seq > top->seq))
            top = c;
    return top;
}

struct path mount_down(struct path p)
{
    struct mount *c;
    while ((c = mount_on(p.mnt, p.ip)) != 0) {
        p.mnt = c;
        p.ip = c->root;
    }
    return p;
}

int mount_up(struct path *p)
{
    struct mount *m = p->mnt;
    if (!m || p->ip != m->root || m->parent == m)
        return 0;
    p->ip = m->where;
    p->mnt = m->parent;
    return 1;
}

/* ip is root or below it in root's filesystem */
static int in_tree(struct inode *root, struct inode *ip)
{
    if (root->sb != ip->sb || root->dev != ip->dev)
        return 0;
    for (int n = 0; n < 4096; n++) {
        if (ip == root)
            return 1;
        if (!ip->parent || ip->parent == ip)
            return 0;
        ip = ip->parent;
    }
    return 0;
}

/* a mount that shows ip (the most recent of several): for the kernel's own
   lookups, which start from an inode */
struct mount *mount_find(struct inode *ip)
{
    struct mount *best = 0;
    struct ns *ns = cur_ns();
    for (int any = 0; any < 2 && !best; any++)     /* the caller's namespace first */
        for (struct mount *m = mounts; m; m = m->next)
            if ((any || m->ns == ns) && (!best || m->seq > best->seq) && in_tree(m->root, ip))
                best = m;
    return best;
}

/* the mount a path is on (its id, as /proc/self/mountinfo numbers it) and
   whether the path is that mount's root (statx: STATX_MNT_ID,
   STATX_ATTR_MOUNT_ROOT); 0: no mount shows it */
struct inode *mount_root_inode(struct mount *m)
{
    return m ? m->root : 0;
}

int mount_id_of(struct path p, int *is_root)
{
    struct mount *m = p.mnt ? p.mnt : mount_find(p.ip);
    *is_root = 0;
    if (!m)
        return 0;
    *is_root = m->root == p.ip;
    return m->id;
}

struct path mount_ns_root(void)
{
    if (!rootmnt)
        return fs_ipath(fs_rootfs());   /* (booting: no mounts yet) */
    struct mount *r = ns_root();
    struct path p = { r, r->root };
    return mount_down(p);
}

int mount_shows(struct inode *root)
{
    for (struct mount *m = mounts; m; m = m->next)
        if (m->root == root)
            return 1;
    return 0;
}

static struct mount *mount_of_root(struct inode *root)
{
    for (struct mount *m = mounts; m; m = m->next)
        if (m->root == root)
            return m;
    return 0;
}

/* xattrs on a RAM filesystem: tmpfs (and the RAM root) keeps them; the
   kernel's own filesystems do not */
int mount_keeps_xattrs(struct inode *ip)
{
    if (ip->sb)
        return 0;
    struct inode *own[] = { procroot, sysroot, ptsroot };
    for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++)
        if (own[i] && own[i]->dev == ip->dev)
            return 0;
    struct mount *m = mount_find(ip);   /* (ramfs, as such, keeps none) */
    if (!m)
        return 1;
    int kind = types[m->type].kind;
    return kind == K_ROOTFS || ((kind == K_TMPFS || kind == K_DEVTMPFS) && types[m->type].magic != 0x858458F6);
}

/* a mount's ext2 instance (every ext2 inode knows its own), or 0 */
static struct ext2_fs *ext2_of(struct mount *m)
{
    return types[m->type].kind == K_EXT2 ? m->root->sb : 0;
}

int mount_covers(struct inode *ip)
{
    for (struct mount *m = ip->mountpoint ? mounts : 0; m; m = m->next)
        if (m->where == ip && m->parent != m && m->ns == cur_ns())
            return 1;
    return 0;
}

int mount_uses(struct blkdev *d)
{
    for (struct mount *m = mounts; m; m = m->next)
        if (ext2_of(m) && ext2_bdev(ext2_of(m)) == d)
            return 1;
    return 0;
}

/* a served filesystem's last mount gone: its server is told (and its requests end) */
static void fuse_last(struct mount *m)
{
    if (types[m->type].kind != K_FUSE)
        return;
    for (struct mount *c = mounts; c; c = c->next)
        if (c != m && types[c->type].kind == K_FUSE && c->root->sb == m->root->sb)
            return;
    struct inode *ip = m->root;
    while (ip->parent && ip->parent != ip && ip->parent->sb == ip->sb)
        ip = ip->parent;                /* (a bind mount of a directory in it: its connection is the same) */
    fuse_umount(ip);
}

/* the disk instance's last mount gone: it is unmounted */
static int ext2_last(struct mount *m, int force)
{
    struct ext2_fs *f = ext2_of(m);
    if (!f)
        return 0;
    for (struct mount *c = mounts; c; c = c->next)
        if (c != m && ext2_of(c) == f)
            return 0;
    /* (pages mapped and written, unmapped since: written now; first, as a
       file waiting for it is held, and an overlay's holds its layers) */
    uvm_flush_mapped();
    if (ovl_uses(f))                    /* (a layer of an overlay: busy; lazily: it stays mounted, unseen) */
        return force ? 0 : -EBUSY;
    return ext2_umount(f, force);
}

/* ---- the table ---- */

/* RAM filesystems whose directories users make and remove: a mount keeps
   what it shows */
static void root_pin(struct mount *m)
{
    int k = types[m->type].kind;
    m->rooted = (k == K_TMPFS || k == K_ROOTFS || k == K_DEVTMPFS || k == K_CGROUP) && !m->root->ops &&
                m->root->heap;
    if (m->rooted)
        m->root->pins++;
}

static struct mount *attach(struct path where, struct inode *root, int type, const char *src, int flags,
                            int *err)
{
    /* a directory on a directory, anything else on anything else */
    if (((where.ip->mode & S_IFMT) == S_IFDIR) != ((root->mode & S_IFMT) == S_IFDIR)) {
        *err = -ENOTDIR;
        return 0;
    }
    if (!where.mnt)
        where.mnt = mount_find(where.ip);
    struct mount *m = kzalloc(sizeof *m);
    if (!m || !where.mnt) {
        kfree(m);
        *err = m ? -EINVAL : -ENOMEM;
        return 0;
    }
    m->id = next_id++;
    m->seq = next_seq++;
    m->parent = where.mnt;
    m->where = where.ip;
    m->root = root;
    m->type = type;
    root_pin(m);
    m->flags = flags;
    m->ns = where.mnt->ns;
    ksnprintf(m->src, sizeof m->src, "%s", src);
    where.ip->mountpoint++;
    if (ns_file(root))
        inode_hold(root);               /* (the namespace lives while its file is mounted) */
    m->next = mounts;
    mounts = m;
    changed(&mount_changes);
    return m;
}

static void group_leave(struct mount *m);

void mount_hold(struct mount *m)
{
    if (m)
        m->holds++;
}

void mount_drop(struct mount *m)
{
    if (m && --m->holds == 0 && m->dead)
        fs_sweep();
}

/* does a mount, or one unmounted but in use, show the RAM filesystem dev? */
static int ram_shown(uint32_t dev)
{
    for (int k = 0; k < 2; k++)
        for (struct mount *c = k ? dead_mounts : mounts; c; c = c->next)
            if (types[c->type].kind == K_TMPFS && c->root->dev == dev)
                return 1;
    return 0;
}

/* the unmounted mounts nothing names any more: freed, and with the last
   one of a tmpfs what is in it (not while an overlay has a layer there) */
static void mounts_sweep(void)
{
    static int busy;
    if (busy)
        return;                         /* (a file let go of below) */
    busy = 1;
    for (struct mount **pp = &dead_mounts; *pp;) {
        struct mount *m = *pp;
        int tmp = types[m->type].kind == K_TMPFS;
        uint32_t dev = tmp ? m->root->dev : 0;
        if (m->holds || (tmp && ovl_uses_dev(dev)) || procs_at(m, 0)) {
            pp = &m->next;
            continue;
        }
        *pp = m->next;
        struct inode *top = m->root;
        while (tmp && top->parent && top->parent != top)
            top = top->parent;
        if (m->rooted)
            m->root->pins--;
        if (!tmp)
            inode_reclaim(m->root);
        else if (!ram_shown(dev))
            fs_tree_free(top);
        kfree(m);
        pp = &dead_mounts;              /* (the list may have changed meanwhile) */
    }
    busy = 0;
}

void fs_sweep(void)
{
    if (dead_mounts)
        mounts_sweep();
    inode_sweep();
}

/* m is no longer mounted. An open file, a working directory or a root may
   still name it (umount -l, -f): it is then a tree of its own, with
   nothing above its root, and freed when none does (fs_sweep: called
   when the work that detached it is done). */
static int busy(struct mount *m);
static void detach(struct mount *m)
{
    int ov = types[m->type].kind == K_OVERLAY, used = ov && busy(m);
    for (struct mount *c = ov ? mounts : 0; c; c = c->next)
        used |= c != m && types[c->type].kind == K_OVERLAY && c->root->sb == m->root->sb;
    if (m->parent != m || !m->ns)       /* (a namespace's bottom mount is on nothing: its
                                           "where" is its own root, another's mount point) */
        m->where->mountpoint--;
    struct inode *where = m->parent != m ? m->where : 0;
    for (struct mount **pp = &mounts; *pp; pp = &(*pp)->next)
        if (*pp == m) {
            *pp = m->next;
            break;
        }
    int held = m->parent != m && ns_file(m->root);
    m->parent = m;
    m->where = m->root;
    group_leave(m);                     /* (its slaves to its master, were it the last) */
    m->master = 0;
    changed(&mount_changes);
    if (held)
        inode_drop(m->root);
    if (ov)
        ovl_umount(m->root, !used);     /* (its last mount, and nothing in it used) */
    m->next = dead_mounts;
    dead_mounts = m;
    m->dead = 1;
    if (where && !where->ops)
        inode_reclaim(where);           /* (removed in another namespace, this mount on it) */
}

static int ext2_last(struct mount *m, int force);

/* m and everything on it (umount -l): the deepest first; a disk
   filesystem whose last mount goes is unmounted */
static void detach_tree(struct mount *m)
{
    for (int again = 1; again;) {
        again = 0;
        for (struct mount *c = mounts; c; c = c->next)
            if (c != m && c->parent == m) {
                detach_tree(c);
                again = 1;
                break;
            }
    }
    ext2_last(m, 1);
    detach(m);
}

/* c is on m, or on something on it */
static int beneath(struct mount *c, struct mount *m)
{
    for (int n = 0; n < 4096 && c->parent != c; n++, c = c->parent)
        if (c->parent == m)
            return 1;
    return 0;
}

/* m listed anew: after what is there, before what is on it */
static void resequence(struct mount *m)
{
    m->seq = next_seq++;
    uint64_t base = m->seq;
    for (uint64_t after = 0;;) {
        struct mount *n = 0;
        for (struct mount *c = mounts; c; c = c->next)
            if (c != m && c->seq > after && c->seq <= base && beneath(c, m) && (!n || c->seq < n->seq))
                n = c;
        if (!n)
            break;
        after = n->seq;
        n->seq = next_seq++;
    }
}

/* ---- propagation: Linux's shared subtrees (Documentation/filesystems/
   sharedsubtree.rst; ticket 0078). Peers are the mounts with the same
   group, in any namespace. A mount made on a shared mount is made on each
   of its peers too, as a peer of it, and on each slave of the group, as
   a slave (a slave that is shared passes it on to its own peers, as their
   peers, and to its own slaves); an unmount goes the same ways. Only
   CAP_SYS_ADMIN mounts or copies namespaces here (no user namespace gives
   it), so whoever set up a peer relation could have mounted there. ---- */

static int next_group = 1;
static int point_in_tree(struct inode *root, struct inode *where);

static int group_has(int g, struct mount *except)
{
    for (struct mount *c = mounts; c; c = c->next)
        if (c != except && c->group == g)
            return 1;
    return 0;
}

/* m leaves its peer group: the last to leave hands the group's slaves to
   the group's own master (or makes them private) */
static void group_leave(struct mount *m)
{
    if (!m->group)
        return;
    int g = m->group;
    m->group = 0;
    if (!group_has(g, 0))
        for (struct mount *c = mounts; c; c = c->next)
            if (c->master == g)
                c->master = m->master;
}

/* mount --make-{shared,slave,private,unbindable} of m (as Linux's
   change_mnt_propagation) */
static void make_prop(struct mount *m, uint64_t type)
{
    if (type == MS_SHARED) {
        if (!m->group)
            m->group = next_group++;
        m->unbindable = 0;
    } else if (type == MS_SLAVE) {
        if (m->group && group_has(m->group, m)) {
            m->master = m->group;       /* a slave of the peers it leaves */
            m->group = 0;
        } else {
            group_leave(m);             /* alone: a slave of what it was a slave of, if any */
        }
        m->unbindable = 0;
    } else {                            /* MS_PRIVATE, MS_UNBINDABLE */
        group_leave(m);
        m->master = 0;
        m->unbindable = type == MS_UNBINDABLE;
    }
}

/* one type, and on m (with rec: what is beneath it in its namespace too) */
static int set_prop(struct mount *m, uint64_t flags, int rec)
{
    uint64_t type = flags & MS_PROPAGATION;
    if (type != MS_SHARED && type != MS_SLAVE && type != MS_PRIVATE && type != MS_UNBINDABLE)
        return -EINVAL;
    make_prop(m, type);
    if (rec)
        for (struct mount *c = mounts; c; c = c->next)
            if (c != m && c->ns == m->ns && beneath(c, m))
                make_prop(c, type);
    changed(&mount_changes);
    return 0;
}

#define PROP_MAX     64                 /* mounts in a tree that propagates */
#define PROP_TARGETS 256
#define PROP_LEVELS  16                 /* slave groups passed through */

struct prop {
    struct mount *n[PROP_MAX];          /* the tree: its top first, a parent before what is on it */
    int up[PROP_MAX];                   /* each one's parent's index */
    int count;
    int groups[PROP_LEVELS + 1][PROP_MAX];  /* [0]: the tree's own groups; then each slave group's copies' */
    int masters[PROP_MAX];              /* the tree's own masters (its copies on peers keep them) */
    struct { struct mount *on; int g, m; } to[PROP_TARGETS];   /* g, m: rows of groups (-1: none);
                                                                   m == -2: masters[] */
    int nto;
};

/* n and what is on it, in the order they were made (parents first) */
static int prop_collect(struct mount *n, struct prop *t)
{
    t->n[0] = n;
    t->up[0] = -1;
    t->count = 1;
    for (uint64_t after = 0;;) {
        struct mount *c = 0;
        for (struct mount *k = mounts; k; k = k->next)
            if (k->seq > after && beneath(k, n) && (!c || k->seq < c->seq))
                c = k;
        if (!c)
            return 0;
        after = c->seq;
        int up = -1;
        for (int i = 0; i < t->count; i++)
            if (t->n[i] == c->parent)
                up = i;
        if (up < 0)
            continue;                   /* (not reached from n: cannot be) */
        if (t->count == PROP_MAX)
            return -ENOMEM;
        t->n[t->count] = c;
        t->up[t->count++] = up;
    }
}

static int in_prop(struct prop *t, struct mount *m)
{
    for (int i = 0; i < t->count; i++)
        if (t->n[i] == m)
            return 1;
    return 0;
}

static void prop_add(struct prop *t, struct mount *on, int g, int m)
{
    if (t->nto < PROP_TARGETS) {
        t->to[t->nto].on = on;
        t->to[t->nto].g = g;
        t->to[t->nto++].m = m;
    }
}

/* where events on group g go: its peers (but from), then its slaves,
   level by level; planned before anything is made (a copy is never
   itself a target) */
static void prop_plan(struct prop *t, int g, struct mount *from)
{
    for (struct mount *c = mounts; c; c = c->next)
        if (c->group == g && c != from && !in_prop(t, c))
            prop_add(t, c, 0, -2);
    int level[PROP_LEVELS + 1], seen[PROP_LEVELS + 1];
    int nl = 1;
    level[0] = g, seen[0] = g;
    int src[PROP_LEVELS + 1];          /* the row the level's copies are slaves of */
    src[0] = 0;
    for (int i = 0; i < nl; i++) {
        for (struct mount *s = mounts; s; s = s->next) {
            if (s->master != level[i] || in_prop(t, s))
                continue;
            if (!s->group) {
                prop_add(t, s, -1, src[i]);     /* a plain slave: copies, slaves */
                continue;
            }
            int known = 0;
            for (int k = 0; k < nl; k++)
                known |= seen[k] == s->group;
            if (known || nl > PROP_LEVELS)
                continue;
            /* a shared slave: its peers get copies that are peers among
               themselves (new groups) and slaves of the source */
            for (int k = 0; k < t->count; k++)
                t->groups[nl][k] = next_group++;
            for (struct mount *u = mounts; u; u = u->next)
                if (u->group == s->group && !in_prop(t, u))
                    prop_add(t, u, nl, src[i]);
            seen[nl] = s->group;
            level[nl] = s->group;
            src[nl] = nl;
            nl++;
        }
    }
}

/* t's tree copied onto on (at the tree's mount point), each copy's
   groups from row g, masters from row m */
static void prop_copy(struct prop *t, struct mount *on, int g, int mrow)
{
    struct mount *made[PROP_MAX];
    struct inode *where = t->n[0]->where;
    if (!point_in_tree(on->root, where))
        return;                         /* (not seen there) */
    for (int k = 0; k < t->count; k++) {
        struct mount *c = t->n[k];
        struct path at = k ? (struct path){ made[t->up[k]], c->where } : (struct path){ on, where };
        int err = 0;
        made[k] = attach(at, c->root, c->type, c->src, c->flags, &err);
        if (!made[k]) {
            if (k)
                detach_tree(made[0]);
            return;
        }
        made[k]->group = g >= 0 ? t->groups[g][k] : 0;
        made[k]->master = mrow == -2 ? t->masters[k] : mrow >= 0 ? t->groups[mrow][k] : 0;
        made[k]->unbindable = c->unbindable;
    }
}

/* n was just put on p (at n->where): made too wherever p's events go. A
   tree put on a shared mount is shared (a mount in it without a group
   gets one of its own) */
static int propagate_mount(struct mount *p, struct mount *n)
{
    if (!p->group)
        return 0;
    struct prop *t = kzalloc(sizeof *t);
    if (!t)
        return -ENOMEM;
    int r = prop_collect(n, t);
    if (r == 0) {
        for (int k = 0; k < t->count; k++) {
            struct mount *c = t->n[k];
            if (!c->group)
                c->group = next_group++;
            t->groups[0][k] = c->group;
            t->masters[k] = c->master;
        }
        prop_plan(t, p->group, p);
        for (int i = 0; i < t->nto; i++)
            prop_copy(t, t->to[i].on, t->to[i].g, t->to[i].m);
    }
    kfree(t);
    return r;
}

static int busy(struct mount *m);

/* m is coming off its parent: its copies on the parent's peers and slaves
   (the same thing mounted at the same place, nothing on them, not in
   use; lazily: whatever is on them goes too) come off as well */
static void propagate_umount(struct mount *m, int lazy)
{
    struct mount *p = m->parent;
    if (p == m || !p->group)
        return;
    struct prop *t = kzalloc(sizeof *t);
    if (!t)
        return;
    t->n[0] = m;
    t->count = 1;
    prop_plan(t, p->group, p);
    for (int i = 0; i < t->nto; i++) {
        struct mount *on = t->to[i].on, *c = 0;
        for (struct mount *k = mounts; k; k = k->next)
            if (k != m && k->parent == on && k->where == m->where && k->root == m->root && k->type == m->type)
                c = k;
        if (!c)
            continue;
        int above = 0;
        for (struct mount *k = mounts; k; k = k->next)
            above |= k != c && k->parent == c;
        if (lazy)
            detach_tree(c);
        else if (!above && !busy(c))
            detach(c);
    }
    kfree(t);
}

static int move(struct mount *m, struct path where)
{
    if (!where.mnt)
        where.mnt = mount_find(where.ip);
    if (!where.mnt)
        return -EINVAL;
    if (where.mnt == m || beneath(where.mnt, m))
        return -ELOOP;                  /* into itself */
    if ((where.ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if (m->parent->group)
        return -EINVAL;                 /* off a shared mount: as Linux, no */
    m->where->mountpoint--;
    m->parent = where.mnt;
    m->where = where.ip;
    where.ip->mountpoint++;
    resequence(m);
    changed(&mount_changes);
    return propagate_mount(where.mnt, m);
}

/* ---- mount namespaces ---- */

static struct mount *next_after(uint64_t after);

/* a new namespace's mounts: a copy of from's, made in the order from's
   were; its bottom mount, or 0 */
struct mount *mount_ns_copy(struct ns *from, struct ns *to)
{
    struct mount *old = from->mnt.root ? from->mnt.root : rootmnt;
    for (struct mount *c = mounts; c; c = c->next)
        c->copy = 0;
    struct mount *r = kzalloc(sizeof *r);
    if (!r)
        return 0;
    *r = *old;
    r->id = next_id++;
    r->seq = next_seq++;
    r->parent = r;
    r->ns = to;
    r->copy = 0;
    r->holds = 0;
    root_pin(r);
    r->next = mounts;
    mounts = r;
    old->copy = r;
    /* parents before what is on them: passes in mount order until all are */
    for (int progress = 1; progress;) {
        progress = 0;
        for (struct mount *c = next_after(0); c; c = next_after(c->seq)) {
            if (c->ns != from || c->copy || !c->parent->copy)
                continue;
            int err = 0;
            struct mount *n = attach((struct path){ c->parent->copy, c->where }, c->root, c->type,
                                     c->src, c->flags, &err);
            if (!n) {
                detach_tree(r);
                return 0;
            }
            n->group = c->group;        /* peers of the originals, slaves of the same */
            n->master = c->master;
            n->unbindable = c->unbindable;
            c->copy = n;
            progress = 1;
        }
    }
    return r;
}

/* a namespace gone: its mounts go (open files keep theirs) */
void mount_ns_free(struct ns *ns)
{
    uvm_flush_mapped();                 /* (as sys_umount: a container's overlay goes with it) */
    if (ns->mnt.root)
        detach_tree(ns->mnt.root);
    ns->mnt.root = 0;
    fs_sweep();
}

/* a place in the namespace just copied: the same place in the copy */
void mount_ns_translate(struct path *p)
{
    if (p->mnt && p->mnt->copy)
        p->mnt = p->mnt->copy;
}

/* boot: dev, proc and tmp on the RAM root, with the kernel's filesystems */
void mount_init(void)
{
    struct inode *rootfs = fs_rootfs(), *ip;
    rootmnt = kzalloc(sizeof *rootmnt);
    if (!rootmnt)
        panic("mount: out of memory");
    rootmnt->id = next_id++;
    rootmnt->seq = next_seq++;
    rootmnt->parent = rootmnt;
    rootmnt->where = rootmnt->root = rootfs;
    rootmnt->type = type_of("rootfs");
    rootmnt->flags = MNT_RELATIME;
    rootmnt->ns = ns_of(0, NS_MNT);     /* the first namespace */
    rootmnt->ns->mnt.root = rootmnt;
    ksnprintf(rootmnt->src, sizeof rootmnt->src, "rootfs");
    mounts = rootmnt;
    struct path rp = { rootmnt, rootfs };
    fs_create(rp, "dev", S_IFDIR | 0755, &ip);
    fs_create(rp, "proc", S_IFDIR | 0555, &ip);
    fs_create(rp, "tmp", S_IFDIR | 01777, &ip);
    devroot = fs_instance();
    ptsroot = fs_instance();
    procroot = fs_instance();
    if (procroot)
        procroot->ino = 1;              /* (Linux's PROC_ROOT_INO: runc looks, to know a real one) */
    sysroot = fs_instance();            /* mounted by init, as on Linux */
    if (!devroot || !ptsroot || !procroot || !sysroot)
        panic("mount: out of memory");
    procroot->mode = S_IFDIR | 0555;
    sysroot->mode = S_IFDIR | 0555;
    mqueue_init();
    fs_create(fs_ipath(devroot), "pts", S_IFDIR | 0755, &ip);
    /* devpts's own ptmx, as Linux's (containers link /dev/ptmx to it:
       systemd-nspawn); 0666, as /dev/ptmx (Linux's ptmxmode= default
       000 is for a /dev that has its own) */
    fs_mknod(fs_ipath(ptsroot), "ptmx", S_IFCHR | 0666, DEV_PTMX);
    struct mount *dev = 0;
    struct path at;
    int err = 0;
    if (fs_lookup_path(rp, "dev", &at) < 0 ||
        !(dev = attach(at, devroot, type_of("devtmpfs"), "devtmpfs", MNT_RELATIME, &err)) ||
        fs_lookup(fs_ipath(devroot), "pts", &ip) < 0 ||
        !attach((struct path){ dev, ip }, ptsroot, type_of("devpts"), "devpts",
                MNT_RELATIME, &err) ||
        fs_lookup_path(rp, "proc", &at) < 0 ||
        !attach(at, procroot, type_of("proc"), "proc", MNT_RELATIME, &err))
        panic("mount: cannot mount /dev, /dev/pts and /proc");
}

/* root=: the disk's ext2 filesystem becomes "/", devtmpfs moves onto its /dev
   (as Linux does with DEVTMPFS_MOUNT); init mounts proc and the rest. */
int mount_root(const char *src, int ro)
{
    /* root=UUID=...: the filesystem wherever its disk turned up */
    static char named[24];
    struct blkdev *d;
    if (memcmp(src, "UUID=", 5) == 0) {
        d = blk_by_uuid(src + 5);
        if (d) {
            ksnprintf(named, sizeof named, "/dev/%s", d->name);
            src = named;
        }
    } else
        d = blk_named(src);
    if (!d) {
        kprintf("rainyday: root=%s: no such disk\n", src);
        return -ENXIO;
    }
    struct inode *root;
    struct ext2_fs *f;
    int r = ext2_mount(d, ro, &f, &root);
    if (r < 0) {
        kprintf("rainyday: root=%s: cannot mount (error %d)\n", src, -r);
        return r;
    }
    ro = ro || ext2_readonly(f);
    struct path rp = { rootmnt, rootmnt->root };
    struct mount *em = attach(rp, root, type_of(ext2_kind(f)), src, (ro ? MNT_RDONLY : 0) | MNT_RELATIME, &r);
    if (!em) {
        ext2_umount(f, 1);
        return r;
    }
    detach(mount_of_root(procroot));
    struct mount *dev = mount_of_root(devroot), *pts = mount_of_root(ptsroot);
    struct path at;
    if (fs_lookup_path((struct path){ em, root }, "dev", &at) == 0 && at.mnt == em &&
        (at.ip->mode & S_IFMT) == S_IFDIR)
        move(dev, at);
    else
        detach(pts), detach(dev);
    kprintf("rainyday: root is %s (%s%s)\n", src, ext2_kind(f), ro ? ", read-only" : "");
    return 0;
}

/* a user string copied in (user_string's slot): the copy, or 0 */
static uint64_t ustr(uint64_t va, size_t max, int slot)
{
    if (!va)
        current->ustr_err = -EFAULT;
    return va ? user_string(va, max, slot) : 0;
}

/* why ustr gave 0: -EFAULT, or -ENAMETOOLONG (no terminator within max) */
static long path_err(void)
{
    return current->ustr_err ? current->ustr_err : -EFAULT;
}

/* something on m in use: a working directory, a root, an open file, or
   another mount */
static int busy(struct mount *m)
{
    for (struct mount *c = mounts; c; c = c->next)
        if (c != m && beneath(c, m))
            return 1;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED)
            continue;
        if (p->cwd.mnt == m || p->root.mnt == m)
            return 1;
        if (!p->fdt)
            continue;
        for (int fd = 0; fd < p->fdt->max; fd++) {
            struct file *f = p->fdt->files[fd];
            struct inode *ip = f && f->kind != FILE_MQUEUE ? f->inode : 0;  /* (the kernel's mount) */
            if (!ip)
                continue;
            if (f->mnt ? f->mnt == m : (ip->sb == m->root->sb && ip->dev == m->root->dev &&
                                        ((ip->mode & S_IFMT) != S_IFDIR || in_tree(m->root, ip))))
                return 1;
        }
    }
    return 0;
}

/* a mount point beneath root: a directory by its parents, a file (one
   bound onto a file: systemd-nspawn's /etc/machine-id) by the directory
   it was found in */
static int point_in_tree(struct inode *root, struct inode *where)
{
    if (in_tree(root, where))
        return 1;
    return (where->mode & S_IFMT) != S_IFDIR && where->dparent && in_tree(root, where->dparent);
}

/* the mounts on src beneath root (MS_REC), copied onto dst, in the order
   they were made; those made from before is the copy's own */
static int copy_below(struct mount *src, struct inode *root, struct mount *dst, uint64_t before)
{
    for (uint64_t after = 0;;) {
        struct mount *c = 0;
        for (struct mount *k = mounts; k; k = k->next)
            if (k->parent == src && k != src && k->seq > after && k->seq < before &&
                point_in_tree(root, k->where) && (!c || k->seq < c->seq))
                c = k;
        if (!c)
            return 0;
        after = c->seq;
        if (c->unbindable)
            continue;                   /* (not copied, nor what is on it: as Linux) */
        int err = 0;
        struct mount *n = attach((struct path){ dst, c->where }, c->root, c->type, c->src, c->flags, &err);
        if (!n)
            return err;
        n->group = c->group;            /* a copy of a shared mount: its peer (as Linux's clone_mnt) */
        n->master = c->master;
        if ((err = copy_below(c, c->root, n, before)) < 0)
            return err;
    }
}

/* MS_BIND: what is at from, seen at where too (with MS_REC, the mounts
   below it as well); the new mount has from's mount's flags */
static int bind(struct path from, struct path where, int rec)
{
    if (ns_file(from.ip)) {             /* (/proc/PID/ns/net: on no mount itself) */
        int e = 0;
        if (ns_of_inode(from.ip)->kind == NS_MNT)
            return -EINVAL;             /* (it could hold itself; Linux takes a newer one's) */
        struct mount *n = attach(where, from.ip, type_of("nsfs"), "nsfs", 0, &e);
        return n ? propagate_mount(n->parent, n) : e;
    }
    if (!from.mnt)
        return -EINVAL;
    if (from.mnt->unbindable)
        return -EINVAL;
    uint64_t before = next_seq;
    int err = 0;
    struct mount *m = attach(where, from.ip, from.mnt->type, from.mnt->src, from.mnt->flags, &err);
    if (!m)
        return err;
    m->group = from.mnt->group;         /* a peer of a shared source, a slave of its master */
    m->master = from.mnt->master;
    if (rec && (err = copy_below(from.mnt, from.ip, m, before)) < 0) {
        detach_tree(m);
        return err;
    }
    return propagate_mount(where.mnt ? where.mnt : m->parent, m);
}

/* a tmpfs option "key=N" (mode= in octal, uid= and gid= in decimal: its
   root's permissions and owner, as logind's /run/user/UID asks) */
static uint32_t opt_num(const char *data, const char *key, uint32_t base, uint32_t dflt)
{
    size_t kl = strlen(key);
    uint32_t v = dflt;                  /* (the last one given counts, as Linux: systemd puts its
                                           defaults first, "mode=0755,...,mode=0700") */
    for (const char *o = data; o && *o;) {
        if (strncmp(o, key, kl) == 0 && o[kl] == '=') {
            uint32_t m = 0;
            const char *d = o + kl + 1;
            while (*d >= '0' && *d < (char)('0' + base))
                m = m * base + (uint32_t)(*d++ - '0');
            if (d > o + kl + 1 && (!*d || *d == ','))
                v = m;
        }
        while (*o && *o != ',')
            o++;
        if (*o == ',')
            o++;
    }
    return v;
}

/* a filesystem of type *t to mount: its root. ext2 on the block device
   dev: one mounted already is shared (as Linux shares a superblock; excl:
   -EBUSY instead), else mounted now and *fresh set (to unmount should
   nothing come to show it); *ro is or-ed with the disk's own. tmpfs: a
   new one, its root's mode from opts. The kernel's own: the one there is. */
/* a bare word in a mount's options ("discard"): the last of word and its
   "no" form counts; -1 neither given */
static int opt_word(const char *opts, const char *word)
{
    int v = -1;
    size_t wl = strlen(word);
    for (const char *o = opts; o && *o;) {
        const char *e = o;
        while (*e && *e != ',')
            e++;
        size_t l = (size_t)(e - o);
        if (l == wl && !strncmp(o, word, wl))
            v = 1;
        else if (l == wl + 2 && !strncmp(o, "no", 2) && !strncmp(o + 2, word, wl))
            v = 0;
        o = *e ? e + 1 : e;
    }
    return v;
}

static int make_root(int *t, struct inode *dev, const char *opts, int *ro, int excl, struct inode **root,
                     struct ext2_fs **fresh)
{
    *fresh = 0;
    switch (types[*t].kind) {
    case K_EXT2: {
        if (!dev)
            return -EINVAL;
        if ((dev->mode & S_IFMT) != S_IFBLK)
            return -ENOTBLK;
        int no = cgdev_allowed(dev->mode, dev->rdev, DEV_READ | (*ro ? 0 : DEV_WRITE));
        if (no < 0)
            return no;
        struct blkdev *d = blk_find(dev->rdev);
        if (!d || !d->sectors)
            return -ENXIO;
        for (struct mount *m = mounts; m; m = m->next) {
            struct ext2_fs *e = ext2_of(m);
            if (e && ext2_bdev(e) == d) {
                if (excl)
                    return -EBUSY;
                *ro = *ro || ext2_readonly(e);
                *t = type_of(ext2_kind(e));
                *root = ext2_root(e);
                return 0;
            }
        }
        struct ext2_fs *e;
        int r = ext2_mount(d, *ro, &e, root);
        if (r < 0)
            return r;
        int dc = opt_word(opts, "discard");
        if (dc >= 0 && (r = ext2_set_discard(e, dc && !*ro && !ext2_readonly(e))) < 0) {
            ext2_umount(e, 1);
            return r;
        }
        *ro = *ro || ext2_readonly(e);
        *t = type_of(ext2_kind(e));
        *fresh = e;
        return 0;
    }
    case K_FUSE:
        return opts ? fuse_mount(opts, root) : -EINVAL;
    case K_AUTOFS:
        return autofs_mount(opts, root);
    case K_OVERLAY:
        return ovl_mount(opts, ro, root);
    case K_TMPFS:
        if (!(*root = fs_instance()))
            return -ENOMEM;
        (*root)->mode = S_IFDIR | (opt_num(opts, "mode", 8, 01777) & 07777);
        (*root)->uid = opt_num(opts, "uid", 10, current ? current->fsuid : 0);
        (*root)->gid = opt_num(opts, "gid", 10, current ? current->fsgid : 0);
        return 0;
    default:
        *root = types[*t].kind == K_PROC ? procroot : types[*t].kind == K_DEVPTS ? ptsroot :
                types[*t].kind == K_SYSFS ? sysroot : types[*t].kind == K_MQUEUE ? mqueue_root() :
                types[*t].kind == K_CGROUP ? cgroup_mount_root() : devroot;
        return 0;
    }
}

long sys_mount(unsigned long src, unsigned long target, unsigned long type, uint64_t flags, unsigned long data)
{
    if ((flags & 0xffff0000) == 0xC0ED0000)
        flags &= ~0xffff0000UL;         /* MS_MGC_VAL, the old magic (bwrap passes it): as Linux, dropped;
                                           its bits are MS_SLAVE's and MS_PRIVATE's among others */
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (landlock_mount() < 0)           /* (Landlock: the mount tree stays as the rules saw it) */
        return -EPERM;
    if (!(target = ustr(target, 4096, 0)))
        return -EFAULT;
    struct path where;
    int r = fs_lookup_path(current->cwd, (const char *)target, &where);
    if (r < 0)
        return r;
    if (flags & MS_REMOUNT) {
        /* the mount's flags, all of them anew (the access-time ones kept
           unless given); without MS_BIND, as Linux, also the filesystem's
           options, of which there are none to change here */
        struct mount *m = where.mnt;
        if (!m || where.ip != m->root)
            return -EINVAL;
        int f = mnt_flags(flags);
        if (!(flags & (MS_NOATIME | MS_NODIRATIME | MS_RELATIME | MS_STRICTATIME)))
            f = (f & ~MNT_ATIME) | (m->flags & MNT_ATIME);
        if (!(flags & MS_BIND) && ext2_of(m)) {     /* (the filesystem itself too, as Linux: root's
                                           remount,rw after the boot's e2fsck) */
            if (!(f & MNT_RDONLY) && ext2_readonly(ext2_of(m))) {
                int r = ext2_set_rw(ext2_of(m), 1);
                if (r < 0)
                    return r;
            } else if ((f & MNT_RDONLY) && !ext2_readonly(ext2_of(m))) {
                sys_sync();
                int r = ext2_set_rw(ext2_of(m), 0);
                if (r < 0)
                    return r;
            }
        }
        m->flags = f;
        changed(&mount_changes);
        return 0;
    }
    if ((flags & MS_PROPAGATION) && !(flags & MS_BIND)) {   /* shared, slave, private, unbindable (MS_REC:
                                           beneath too); with MS_BIND a bind, the type not looked at, as Linux */
        if (!where.mnt || where.ip != where.mnt->root)
            return -EINVAL;
        return set_prop(where.mnt, flags, (flags & MS_REC) != 0);
    }
    if (!(src = ustr(src, 4096, 1)))
        return -EFAULT;
    if (flags & MS_MOVE) {
        struct path from;
        if ((r = fs_lookup_path(current->cwd, (const char *)src, &from)) < 0)
            return r;
        if (from.ip != from.mnt->root || from.mnt->parent == from.mnt)
            return -EINVAL;             /* (a namespace's bottom mount stays) */
        return move(from.mnt, where);
    }
    if (flags & MS_BIND) {
        struct path from;
        if ((r = fs_lookup_path(current->cwd, (const char *)src, &from)) < 0)
            return r;
        return bind(from, where, (flags & MS_REC) != 0);
    }
    if ((where.ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if (!(type = ustr(type, 64, 2)))
        return -EFAULT;
    int t = type_of((const char *)type);
    if (t < 0 || types[t].kind == K_ROOTFS || types[t].kind == K_NSFS)
        return -ENODEV;
    const char *opts = data ? (const char *)(unsigned long)ustr(data, 4096, 3) : 0;
    int f = mnt_flags(flags);
    struct inode *dev = 0;
    if (types[t].kind == K_EXT2 && (r = fs_lookup(current->cwd, (const char *)src, &dev)) < 0)
        return r;
    struct inode *root;
    struct ext2_fs *fresh;
    int ro = f & MNT_RDONLY;
    /* (an overlay walks to each of its layers: more places than a call
       holds on to by itself) */
    where.ip->pins++;
    mount_hold(where.mnt);
    r = make_root(&t, dev, opts, &ro, 0, &root, &fresh);
    where.ip->pins--;
    if (r < 0) {
        mount_drop(where.mnt);
        return r;
    }
    struct mount *made = attach(where, root, t, (const char *)src, f | (ro ? MNT_RDONLY : 0), &r);
    mount_drop(where.mnt);
    if (!made) {
        if (fresh)
            ext2_umount(fresh, 1);
        if (types[t].kind == K_FUSE)
            fuse_umount(root);
        if (types[t].kind == K_AUTOFS)
            autofs_umount(root);
        if (types[t].kind == K_OVERLAY)
            ovl_umount(root, 1);
        if (types[t].kind == K_TMPFS)
            fs_tree_free(root);
        return r;
    }
    return propagate_mount(made->parent, made);
}

long sys_umount(unsigned long target, int flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (landlock_mount() < 0)           /* (Landlock: the mount tree stays as the rules saw it) */
        return -EPERM;
    if (!(target = ustr(target, 4096, 0)))
        return -EFAULT;
    /* (a file a mapping wrote is held till it is written, unmapped since or
       not: written now, or an overlay it is on would stay for good, and
       with it its layers' disk) */
    uvm_flush_mapped();
    struct path p;
    int r = fs_lookup_path(current->cwd, (const char *)target, &p);
    if (r < 0)
        return r;
    /* the top of what is mounted there, as Linux (LOOKUP_MOUNTPOINT): a
       "." whose mount has another on it since (pivot_root(".", ".") puts
       the old root on the new; systemd's umount2(".") takes that off) */
    p = mount_down(p);
    struct mount *m = p.mnt;
    if (!m || p.ip != m->root || m->parent == m)
        return -EINVAL;
    int force = flags & (MNT_FORCE | MNT_DETACH);
    if (!force && busy(m))
        return -EBUSY;
    /* its copies on the parent's peers and slaves first (each service
       systemd starts has a namespace that is a slave of the root's): with
       them still there no mount was the last, and a FAT's fatfs was never
       told to close (the volume left marked dirty) nor an ext4 unmounted */
    propagate_umount(m, (flags & MNT_DETACH) != 0);
    if ((r = ext2_last(m, force)) < 0)  /* the filesystem's last mount: it goes */
        return r;                       /* (an overlay's layer: busy; its copies are off already) */
    fuse_last(m);
    if (types[m->type].kind == K_AUTOFS)
        autofs_umount(m->root);
    struct blkdev *bd = ext2_of(m) ? ext2_bdev(ext2_of(m)) : 0;
    if (flags & MNT_DETACH)
        detach_tree(m);
    else
        detach(m);
    loop_released(bd);                  /* (a loop device set to clear itself) */
    fs_sweep();
    return 0;
}

/* pivot_root: the mount at new_root becomes the caller's root, where the
   root's mount was; that one moves to put_old, at or under new_root.
   Processes whose root or working directory was the old root follow.
   As on Linux, the initial RAM root is not a mount and cannot be
   pivoted (switch_root is for that). */
long sys_pivot_root(unsigned long unew, unsigned long uold)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (landlock_mount() < 0)           /* (Landlock: the mount tree stays as the rules saw it) */
        return -EPERM;
    if (!(unew = ustr(unew, 4096, 0)) || !(uold = ustr(uold, 4096, 1)))
        return -EFAULT;
    struct path nroot, put_old;
    int r;
    if ((r = fs_lookup_path(current->cwd, (const char *)unew, &nroot)) < 0 ||
        (r = fs_lookup_path(current->cwd, (const char *)uold, &put_old)) < 0)
        return r;
    if ((nroot.ip->mode & S_IFMT) != S_IFDIR || (put_old.ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    struct path root = fs_root_path();
    struct mount *old = root.mnt, *nm = nroot.mnt;
    /* Linux's checks, in its order: nothing on the root's own mount */
    int ramroot = types[old->type].kind == K_ROOTFS;
    if (!ramroot && (nroot.mnt == old || put_old.mnt == old))
        return -EBUSY;
    if (ramroot || root.ip != old->root)
        return -EINVAL;                 /* the root is not a mount */
    if (nroot.ip != nm->root || nm->parent == nm)
        return -EINVAL;                 /* nor is new_root */
    if (!fs_path_under(put_old, nroot))
        return -EINVAL;                 /* put_old: under new_root */
    if (!fs_path_under(nroot, root))
        return -EINVAL;                 /* new_root: reachable from the root */
    if (put_old.mnt->group || nm->parent->group || old->parent->group)
        return -EINVAL;                 /* shared: as Linux (make them private or slaves first) */
    struct path where = { old->parent, old->where };
    nm->where->mountpoint--;            /* new_root where the root was */
    nm->parent = where.mnt;
    nm->where = where.ip;
    where.ip->mountpoint++;
    old->where->mountpoint--;           /* the old root on put_old */
    old->parent = put_old.mnt;
    old->where = put_old.ip;
    put_old.ip->mountpoint++;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED)
            continue;
        if (p->root.mnt == old && p->root.ip == old->root)
            p->root = nroot;
        if (p->cwd.mnt == old && p->cwd.ip == old->root)
            p->cwd = nroot;
    }
    nm->seq = old->seq;                 /* first, where the root was */
    resequence(old);
    return 0;
}

long sys_chroot(unsigned long path)
{
    /* (in a sandbox-only user namespace too, 0209: no_new_privs is set
       there, so a set-uid program cannot be fooled by the new root) */
    /* (Linux's order: the path, then search permission on it, then the
       capability: EFAULT, ENAMETOOLONG, ENOENT, ENOTDIR, EACCES before EPERM) */
    if (!(path = ustr(path, 4096, 0)))
        return path_err();
    struct path p;
    int r = fs_lookup_path(current->cwd, (const char *)path, &p);
    if (r < 0)
        return r;
    if ((p.ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if ((r = may(p.ip, 1)) < 0)
        return r;
    if (!capable(CAP_SYS_CHROOT) && !(userns_sandboxed(current) && current->no_new_privs))
        return -EPERM;
    fs_set_root(p);
    return 0;
}

long sys_sync(void)
{
    /* what shared mappings changed (and those unmapped since), then every dirty block */
    uvm_flush_mapped();
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].mm)
            uvm_writeback(procs[i].mm, 0, USER_TOP);
    int r = bsync();
    int f = blk_flush_all(0);           /* (and the disks' write caches) */
    ext2_discard_commit_all();
    return r ? r : f;
}

/* at power off: write everything and mark each disk filesystem clean
   (once: a second umount of one finds it gone) */
void mount_shutdown(void)
{
    sys_sync();
    for (struct mount *m = mounts; m; m = m->next)
        if (ext2_of(m))
            ext2_umount(ext2_of(m), 1);
    blk_flush_all(1);                   /* (what the umounts wrote: every disk, said) */
}

/* a mount's options, as /proc/mounts shows them */
static void mnt_opts(int f, char *buf, size_t n)
{
    ksnprintf(buf, n, "%s%s%s%s%s%s%s%s", f & MNT_RDONLY ? "ro" : "rw", f & MNT_NOSUID ? ",nosuid" : "",
              f & MNT_NODEV ? ",nodev" : "", f & MNT_NOEXEC ? ",noexec" : "",
              f & MNT_NOSYMFOLLOW ? ",nosymfollow" : "",
              f & MNT_NOATIME ? ",noatime" : "", f & MNT_NODIRATIME ? ",nodiratime" : "",
              f & MNT_RELATIME ? ",relatime" : "");
}

/* the next mount in mount order after seq after, or 0 */
static struct mount *next_after(uint64_t after)
{
    struct mount *m = 0;
    for (struct mount *c = mounts; c; c = c->next)
        if (c->seq > after && (!m || c->seq < m->seq))
            m = c;
    return m;
}

static void mount_point(struct mount *m, char *dir, size_t n)
{
    if (m->parent == m)
        ksnprintf(dir, n, "/");
    else if (fs_name(m->parent, m->where, dir, n) < 0)     /* (a file's mount point too) */
        ksnprintf(dir, n, "?");
}

/* a field of /proc/mounts or mountinfo: space, tab, newline and backslash
   as \ooo (Linux's mangle; systemd and libmount unescape them: a path
   with a space split the line otherwise) */
static const char *mangle(const char *s, char *out, size_t n)
{
    size_t k = 0;
    for (; *s && k + 5 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\\') {
            out[k++] = '\\';
            out[k++] = (char)('0' + (c >> 6));
            out[k++] = (char)('0' + ((c >> 3) & 7));
            out[k++] = (char)('0' + (c & 7));
        } else {
            out[k++] = (char)c;
        }
    }
    out[k] = 0;
    return out;
}

/* /proc/mounts: what is mounted where, as the reader sees it */
int mount_describe(struct proc *p, char *buf, size_t n)
{
    if (n == 0)
        return 0;
    struct ns *ns = ns_of(p ? p : current, NS_MNT);
    int len = 0;
    for (struct mount *m = next_after(0); m && len < (int)n; m = next_after(m->seq)) {
        if (m->ns != ns)
            continue;
        char dir[256], opts[64], md[400], ms[400];
        mount_point(m, dir, sizeof dir);
        mnt_opts(m->flags, opts, sizeof opts);
        if (ext2_of(m) && ext2_discard(ext2_of(m)) && strlen(opts) + 9 < sizeof opts)
            memcpy(opts + strlen(opts), ",discard", 9);
        len += ksnprintf(buf + len, n - (size_t)len, "%s %s %s %s 0 0\n", mangle(m->src, ms, sizeof ms),
                         mangle(dir, md, sizeof md), types[m->type].name, opts);
    }
    return len < (int)n ? len : (int)n - 1;
}

/* /proc/PID/mountinfo: id, parent's id, device, the root of the mount in
   its filesystem, mount point, options; "-", type, source, the
   filesystem's own options */
int mount_describe_info(struct proc *p, char *buf, size_t n)
{
    if (n == 0)
        return 0;
    struct ns *ns = ns_of(p ? p : current, NS_MNT);
    int len = 0;
    for (struct mount *m = next_after(0); m && len < (int)n; m = next_after(m->seq)) {
        if (m->ns != ns)
            continue;
        char dir[256], root[256], opts[64], md[400], mr[400], ms[400];
        mount_point(m, dir, sizeof dir);
        struct ns *nf = ns_of_inode(m->root);
        if (nf)
            ksnprintf(root, sizeof root, "%s:[%lu]", ns_kind_name(nf->kind), (unsigned long)nf->inode.ino);
        else if (fs_inner_path(m->root, root, sizeof root) < 0)
            ksnprintf(root, sizeof root, "/");
        mnt_opts(m->flags, opts, sizeof opts);
        int sbro = ext2_of(m) && ext2_readonly(ext2_of(m));
        /* the filesystem's own options: a tmpfs's mode, uid and gid where
           they are not the defaults (1777, 0, 0), as Linux shows them */
        char sopt[64];
        ksnprintf(sopt, sizeof sopt, "%s%s", sbro ? "ro" : "rw",
                  ext2_of(m) && ext2_discard(ext2_of(m)) ? ",discard" : "");
        if (types[m->type].kind == K_TMPFS) {
            struct inode *top = m->root;
            for (int i = 0; i < 4096 && top->parent && top->parent != top && top->parent->dev == top->dev; i++)
                top = top->parent;
            size_t sl = strlen(sopt);
            unsigned md = top->mode & 07777;
            if (md != 01777)                /* (in octal: ksnprintf has no %o) */
                sl += (size_t)(md >> 9 ? ksnprintf(sopt + sl, sizeof sopt - sl, ",mode=%u%u%u%u", md >> 9,
                                                   (md >> 6) & 7, (md >> 3) & 7, md & 7)
                                       : ksnprintf(sopt + sl, sizeof sopt - sl, ",mode=%u%u%u",
                                                   (md >> 6) & 7, (md >> 3) & 7, md & 7));
            if (top->uid && sl < sizeof sopt)
                sl += (size_t)ksnprintf(sopt + sl, sizeof sopt - sl, ",uid=%u", top->uid);
            if (top->gid && sl < sizeof sopt)
                ksnprintf(sopt + sl, sizeof sopt - sl, ",gid=%u", top->gid);
        }
        /* the optional fields: its peer group, the group it is a slave of */
        char tags[48];
        int tl = 0;
        tags[0] = 0;
        if (m->group)
            tl += ksnprintf(tags + tl, sizeof tags - (size_t)tl, " shared:%d", m->group);
        if (m->master)
            tl += ksnprintf(tags + tl, sizeof tags - (size_t)tl, " master:%d", m->master);
        if (m->unbindable)
            ksnprintf(tags + tl, sizeof tags - (size_t)tl, " unbindable");
        int ov = types[m->type].kind == K_OVERLAY;
        len += ksnprintf(buf + len, n - (size_t)len, "%d %d %u:%u %s %s %s%s - %s %s %s%s%s\n", m->id,
                         m->parent->id, (m->root->dev >> 8) & 0xFFF, m->root->dev & 0xFF,
                         mangle(root, mr, sizeof mr), mangle(dir, md, sizeof md), opts, tags, types[m->type].name,
                         mangle(m->src, ms, sizeof ms), sopt, ov ? "," : "", ov ? ovl_opts(m->root) : "");
    }
    return len < (int)n ? len : (int)n - 1;
}

struct statfs_k {
    int64_t f_type, f_bsize;
    uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    int32_t f_fsid[2];
    int64_t f_namelen, f_frsize, f_flags, f_spare[4];
};

/* statfs for a file on a mounted filesystem (seen through p.mnt); 0 for the RAM root's */
int mount_statfs(struct path p, void *out)
{
    struct inode *ip = p.ip;
    struct mount *m = p.mnt ? p.mnt : mount_find(ip);
    if (!m || types[m->type].kind == K_ROOTFS)
        return 0;
    struct statfs_k *st = out;
    memset(st, 0, sizeof *st);
    st->f_type = types[m->type].magic;
    st->f_namelen = 255;
    st->f_flags = 0x20 | m->flags;     /* ST_VALID, and the mount's */
    st->f_fsid[0] = (int32_t)ip->dev;
    if (types[m->type].kind == K_EXT2) {
        uint64_t bsize, blocks, bfree, files, ffree;
        if (ext2_statfs(ext2_of(m), &bsize, &blocks, &bfree, &files, &ffree) < 0)
            return 0;
        st->f_bsize = st->f_frsize = (int64_t)bsize;
        st->f_blocks = blocks;
        st->f_bfree = st->f_bavail = bfree;
        st->f_files = files;
        st->f_ffree = ffree;
    } else if (types[m->type].kind == K_OVERLAY) {      /* the upper layer's room */
        struct inode *top = ovl_top(m->root);
        struct path tp = { mount_find(top), top };
        struct statfs_k in;
        if (tp.mnt && tp.mnt != m && mount_statfs(tp, &in)) {
            in.f_type = st->f_type, in.f_flags = st->f_flags, in.f_fsid[0] = st->f_fsid[0];
            *st = in;
        } else {
            st->f_bsize = st->f_frsize = PAGE_SIZE;
            st->f_blocks = frames_total();
            st->f_bfree = st->f_bavail = frames_free() + ext2_cached;
        }
    } else if (types[m->type].kind == K_FUSE) {
        uint64_t bsize, blocks, bfree, bavail, files, ffree;
        if (fuse_statfs(m->root, &bsize, &blocks, &bfree, &bavail, &files, &ffree) < 0)
            return 0;
        st->f_bsize = st->f_frsize = (int64_t)bsize;
        st->f_blocks = blocks;
        st->f_bfree = bfree;
        st->f_bavail = bavail;
        st->f_files = files;
        st->f_ffree = ffree;
    } else {
        st->f_bsize = st->f_frsize = PAGE_SIZE;
        if (types[m->type].kind == K_TMPFS || types[m->type].kind == K_DEVTMPFS) {
            st->f_blocks = frames_total();
            st->f_bfree = st->f_bavail = frames_free() + ext2_cached;
        }
    }
    return 1;
}

/* ---- the new mount API: fsopen, fsconfig, fsmount, fspick, open_tree,
   move_mount, mount_setattr ----

   A filesystem is made in a context (fsopen, a descriptor): told its
   source and options (fsconfig), then made (FSCONFIG_CMD_CREATE). The
   mount fsmount makes of it, and the one open_tree(OPEN_TREE_CLONE)
   copies, is on nothing and in no namespace: a tree of its own, ".." at
   its top staying there, until move_mount puts it somewhere; one never
   put anywhere goes when its last descriptor is closed. */

#define FSOPEN_CLOEXEC          1
#define FSPICK_CLOEXEC          1
#define FSPICK_SYMLINK_NOFOLLOW 2
#define FSPICK_NO_AUTOMOUNT     4
#define FSPICK_EMPTY_PATH       8
#define FSMOUNT_CLOEXEC         1
#define FSCONFIG_SET_FLAG        0
#define FSCONFIG_SET_STRING      1
#define FSCONFIG_SET_BINARY      2
#define FSCONFIG_SET_PATH        3
#define FSCONFIG_SET_PATH_EMPTY  4
#define FSCONFIG_SET_FD          5
#define FSCONFIG_CMD_CREATE      6
#define FSCONFIG_CMD_RECONFIGURE 7
#define FSCONFIG_CMD_CREATE_EXCL 8
#define MOUNT_ATTR_RDONLY      0x1
#define MOUNT_ATTR_NOSUID      0x2
#define MOUNT_ATTR_NODEV       0x4
#define MOUNT_ATTR_NOEXEC      0x8
#define MOUNT_ATTR__ATIME      0x70
#define MOUNT_ATTR_RELATIME    0x0
#define MOUNT_ATTR_NOATIME     0x10
#define MOUNT_ATTR_STRICTATIME 0x20
#define MOUNT_ATTR_NODIRATIME  0x80
#define MOUNT_ATTR_IDMAP       0x100000
#define MOUNT_ATTR_NOSYMFOLLOW 0x200000
#define MOUNT_ATTR_VALID       (MOUNT_ATTR_RDONLY | MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV | MOUNT_ATTR_NOEXEC | \
                                MOUNT_ATTR__ATIME | MOUNT_ATTR_NODIRATIME | MOUNT_ATTR_IDMAP | \
                                MOUNT_ATTR_NOSYMFOLLOW)
#define OPEN_TREE_CLONE         1
#define OPEN_TREE_CLOEXEC       02000000
#define MOVE_MOUNT_F_SYMLINKS   0x01
#define MOVE_MOUNT_F_AUTOMOUNTS 0x02
#define MOVE_MOUNT_F_EMPTY_PATH 0x04
#define MOVE_MOUNT_T_SYMLINKS   0x10
#define MOVE_MOUNT_T_AUTOMOUNTS 0x20
#define MOVE_MOUNT_T_EMPTY_PATH 0x40
#define AT_SYMLINK_NOFOLLOW_    0x100
#define AT_NO_AUTOMOUNT_        0x800
#define AT_EMPTY_PATH_          0x1000
#define AT_RECURSIVE_           0x8000

enum { CTX_SETTING, CTX_MADE, CTX_MOUNTED, CTX_PICKED };

struct fsctx {
    int type;                           /* index into types[] */
    int phase;
    char src[64];
    struct inode *srcip;                /* the source, when given as a place */
    char opts[4096];                    /* "key=value,...": tmpfs's mode=, an overlay's layers */
    int ro;                             /* "ro": the filesystem read-only */
    struct mount *anon;                 /* made: the mount fsmount hands out */
    struct mount *pick;                 /* fspick's */
    uint32_t made_dev;                  /* made and mounted: its RAM filesystem's st_dev (0: none),
                                           what a reconfiguration after fsmount changes */
};

int mount_is_top(struct path p)
{
    return p.mnt && p.mnt->parent == p.mnt && p.ip == p.mnt->root;
}

/* a mount on nothing, in no namespace (its root counts as its mount
   point, so that detach() has one to let go of) */
static struct mount *anon_new(struct inode *root, int type, const char *src, int flags)
{
    struct mount *m = kzalloc(sizeof *m);
    if (!m)
        return 0;
    m->id = next_id++;
    m->seq = next_seq++;
    m->parent = m;
    m->where = m->root = root;
    root->mountpoint++;
    m->type = type;
    root_pin(m);
    m->flags = flags;
    ksnprintf(m->src, sizeof m->src, "%s", src);
    m->next = mounts;
    mounts = m;
    return m;
}

static int anon(struct mount *m)
{
    return m->parent == m && !m->ns;
}

/* the last descriptor of an fsmount or open_tree mount closed: if it was
   never put anywhere, it and what is on it go */
void mount_anon_close(void *pm)
{
    struct mount *m = pm;
    if (!anon(m))
        return;
    struct blkdev *bd = ext2_of(m) ? ext2_bdev(ext2_of(m)) : 0;
    detach_tree(m);
    loop_released(bd);
    fs_sweep();
}

void mount_ctx_close(void *pc)
{
    struct fsctx *c = pc;
    if (!c)
        return;
    if (c->anon)
        mount_anon_close(c->anon);
    mount_drop(c->pick);
    kfree(c);
}

/* a descriptor naming the root of m (fsmount, open_tree): it owns m while
   m is on nothing */
static long tree_fd(struct mount *m, struct inode *ip, int own, int cloexec)
{
    struct file *f = file_open_path(ip, 0);
    if (!f)
        return -ENOMEM;
    mount_hold(f->mnt = m);
    f->priv = own ? m : 0;
    int fd = fd_install(f, 0, cloexec);
    if (fd < 0) {
        f->priv = 0;                    /* (m stays the caller's) */
        file_close(f);
    }
    return fd;
}

static struct fsctx *ctx_of(long fd)
{
    struct file *f = fd_get(fd);
    return f && f->kind == FILE_FSCTX ? f->priv : 0;
}

static long ctx_fd(struct fsctx *c, int cloexec)
{
    struct file *f = file_new(FILE_FSCTX, 2);
    if (!f) {
        kfree(c);
        return -ENOMEM;
    }
    f->priv = c;
    int fd = fd_install(f, 0, cloexec);
    if (fd < 0)
        file_close(f);
    return fd;
}

long sys_fsopen(unsigned long name, unsigned flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (flags & ~(unsigned)FSOPEN_CLOEXEC)
        return -EINVAL;
    if (!(name = ustr(name, 64, 0)))
        return -EFAULT;
    int t = type_of((const char *)name);
    if (t < 0 || types[t].kind == K_ROOTFS || types[t].kind == K_NSFS)
        return -ENODEV;
    struct fsctx *c = kzalloc(sizeof *c);
    if (!c)
        return -ENOMEM;
    c->type = t;
    return ctx_fd(c, flags & FSOPEN_CLOEXEC);
}

long sys_fspick(long dfd, uint64_t path, unsigned flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (flags & ~(unsigned)(FSPICK_CLOEXEC | FSPICK_SYMLINK_NOFOLLOW | FSPICK_NO_AUTOMOUNT | FSPICK_EMPTY_PATH))
        return -EINVAL;
    struct path p;
    int r = path_at(dfd, path, ((flags & FSPICK_SYMLINK_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW_ : 0) |
                                   ((flags & FSPICK_EMPTY_PATH) ? AT_EMPTY_PATH_ : 0), &p);
    if (r < 0)
        return r;
    if (!p.mnt || p.ip != p.mnt->root)
        return -EINVAL;                 /* (the root of a mount) */
    struct fsctx *c = kzalloc(sizeof *c);
    if (!c)
        return -ENOMEM;
    c->type = p.mnt->type;
    c->phase = CTX_PICKED;
    mount_hold(c->pick = p.mnt);
    c->ro = ext2_of(p.mnt) && ext2_readonly(ext2_of(p.mnt));
    return ctx_fd(c, flags & FSPICK_CLOEXEC);
}

/* a "key=value" for the filesystem: tmpfs's are known, others taken */
static int ctx_option(struct fsctx *c, const char *key, const char *value)
{
    static const char *const tmpfs_keys[] = { "mode", "size", "nr_blocks", "nr_inodes", "uid", "gid",
                                              "huge", "mpol", "inode64", "inode32", "noswap", 0 };
    if (types[c->type].kind == K_TMPFS) {
        int known = 0;
        for (int i = 0; tmpfs_keys[i]; i++)
            if (strcmp(key, tmpfs_keys[i]) == 0)
                known = 1;
        if (!known)
            return -EINVAL;
    }
    size_t len = strlen(c->opts);
    int n = ksnprintf(c->opts + len, sizeof c->opts - len, "%s%s%s%s", len ? "," : "", key,
                      value ? "=" : "", value ? value : "");
    return n < 0 || (size_t)n >= sizeof c->opts - len ? -EINVAL : 0;
}

static int ctx_create(struct fsctx *c, int excl)
{
    if (c->phase != CTX_SETTING)
        return -EBUSY;
    if (types[c->type].kind == K_EXT2 && !c->srcip) {
        if (!c->src[0])
            return -EINVAL;
        int r = fs_lookup(current->cwd, c->src, &c->srcip);
        if (r < 0)
            return r;
    }
    struct inode *root;
    struct ext2_fs *fresh;
    int t = c->type, ro = c->ro;
    int r = make_root(&t, c->srcip, c->opts, &ro, excl, &root, &fresh);
    if (r < 0)
        return r;
    c->anon = anon_new(root, t, c->src[0] ? c->src : types[t].name, (ro ? MNT_RDONLY : 0) | MNT_RELATIME);
    if (!c->anon) {
        if (fresh)
            ext2_umount(fresh, 1);
        if (types[t].kind == K_OVERLAY)
            ovl_umount(root, 1);
        if (types[t].kind == K_TMPFS)
            fs_tree_free(root);
        return -ENOMEM;
    }
    c->type = t;
    c->ro = ro;
    c->phase = CTX_MADE;
    return 0;
}

long sys_fsconfig(long fd, unsigned cmd, unsigned long key, unsigned long value, int aux)
{
    struct fsctx *c = ctx_of(fd);
    if (!c)
        return fd_get(fd) ? -EINVAL : -EBADF;
    if (key && !(key = ustr(key, 256, 0)))
        return -EFAULT;
    const char *k = key ? (const char *)key : 0;
    switch (cmd) {
    case FSCONFIG_CMD_CREATE:
    case FSCONFIG_CMD_CREATE_EXCL:
        if (key || value || aux)
            return -EINVAL;
        return ctx_create(c, cmd == FSCONFIG_CMD_CREATE_EXCL);
    case FSCONFIG_CMD_RECONFIGURE:
        if (key || value || aux)
            return -EINVAL;
        if (c->phase != CTX_PICKED)
            return -EBUSY;
        /* the filesystem's own options: of them, only "ro" and "rw" change
           anything: a disk filesystem made writable (the root, after the
           boot's e2fsck: mount(8) takes this way) or read-only */
        if (c->pick && ext2_of(c->pick) && !c->ro != !ext2_readonly(ext2_of(c->pick))) {
            if (c->ro)
                sys_sync();
            int r = ext2_set_rw(ext2_of(c->pick), !c->ro);
            if (r < 0)
                return r;
        }
        uint32_t dev = c->pick ? (c->pick->root->sb ? 0 : c->pick->root->dev) : c->made_dev;
        if (c->ro && dev && types[c->type].kind == K_TMPFS) {
            /* a RAM filesystem made read-only (systemd's credentials, once
               written): every mount of it, as Linux's superblock flag is
               seen through each (there is no flag of the filesystem's own
               here, so "rw" does not undo it) */
            for (struct mount *m = mounts; m; m = m->next)
                if (!m->root->sb && m->root->dev == dev)
                    m->flags |= MNT_RDONLY;
            changed(&mount_changes);
        }
        return 0;
    case FSCONFIG_SET_FLAG:
        if (!k || value || aux)
            return -EINVAL;
        break;
    case FSCONFIG_SET_STRING:
        if (!k || !value || aux)
            return -EINVAL;
        if (!(value = ustr(value, 4096, 1)))
            return -EFAULT;
        break;
    case FSCONFIG_SET_PATH:
    case FSCONFIG_SET_PATH_EMPTY:
    case FSCONFIG_SET_FD:
        if (!k || (cmd == FSCONFIG_SET_FD ? value != 0 : !value))
            return -EINVAL;
        break;
    case FSCONFIG_SET_BINARY:
        if (!k || !value || aux <= 0)
            return -EINVAL;
        return -EINVAL;                 /* (no filesystem here takes one) */
    default:
        return -EOPNOTSUPP;
    }
    if (c->phase == CTX_MADE)
        return -EBUSY;
    if (c->phase == CTX_MOUNTED) {      /* mounted: what follows reconfigures it, as Linux */
        if (!c->made_dev)
            return -EBUSY;
        c->phase = CTX_PICKED;
    }
    if (cmd == FSCONFIG_SET_FLAG) {
        if (strcmp(k, "ro") == 0 || strcmp(k, "rw") == 0) {
            c->ro = k[1] == 'o';
            return 0;
        }
        if (types[c->type].kind == K_TMPFS && strcmp(k, "noswap") != 0 && strcmp(k, "inode64") != 0 &&
            strcmp(k, "inode32") != 0)
            return -EINVAL;
        return c->phase == CTX_PICKED ? 0 : ctx_option(c, k, 0);
    }
    if (strcmp(k, "source") == 0) {
        if (c->phase == CTX_PICKED)
            return -EINVAL;
        if (c->src[0])
            return -EINVAL;             /* (given once) */
        if (cmd == FSCONFIG_SET_STRING) {
            ksnprintf(c->src, sizeof c->src, "%s", (const char *)value);
            return 0;
        }
        struct path p;
        if (cmd == FSCONFIG_SET_FD) {
            struct file *f = fd_get_raw(aux);
            if (!f || !f->inode)
                return -EBADF;
            p.ip = f->inode;
            ksnprintf(c->src, sizeof c->src, "none");
            fs_name(f->mnt, f->inode, c->src, sizeof c->src);
        } else {
            int r = path_at(aux, value, cmd == FSCONFIG_SET_PATH_EMPTY ? AT_EMPTY_PATH_ : 0, &p);
            if (r < 0)
                return r;
            ksnprintf(c->src, sizeof c->src, "none");
            fs_name(p.mnt, p.ip, c->src, sizeof c->src);   /* (not the program's string again) */
        }
        c->srcip = p.ip;
        return 0;
    }
    if (cmd != FSCONFIG_SET_STRING)
        return -EINVAL;
    return c->phase == CTX_PICKED ? 0 : ctx_option(c, k, (const char *)value);
}

/* MOUNT_ATTR_* as a mount's flags (the access-time ones from atime) */
static int attr_flags(uint64_t attr)
{
    int f = 0;
    if (attr & MOUNT_ATTR_RDONLY)
        f |= MNT_RDONLY;
    if (attr & MOUNT_ATTR_NOSUID)
        f |= MNT_NOSUID;
    if (attr & MOUNT_ATTR_NODEV)
        f |= MNT_NODEV;
    if (attr & MOUNT_ATTR_NOEXEC)
        f |= MNT_NOEXEC;
    if (attr & MOUNT_ATTR_NODIRATIME)
        f |= MNT_NODIRATIME;
    if (attr & MOUNT_ATTR_NOSYMFOLLOW)
        f |= MNT_NOSYMFOLLOW;
    return f;
}

/* the access-time setting: relatime, noatime or strictatime; -1: none of them */
static int atime_flags(uint64_t attr)
{
    switch (attr & MOUNT_ATTR__ATIME) {
    case MOUNT_ATTR_RELATIME:    return MNT_RELATIME;
    case MOUNT_ATTR_NOATIME:     return MNT_NOATIME;
    case MOUNT_ATTR_STRICTATIME: return 0;
    }
    return -1;
}

long sys_fsmount(long fd, unsigned flags, unsigned attr)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (flags & ~(unsigned)FSMOUNT_CLOEXEC)
        return -EINVAL;
    if ((attr & ~(unsigned)MOUNT_ATTR_VALID) || (attr & MOUNT_ATTR_IDMAP))
        return -EINVAL;
    int at = atime_flags(attr);
    if (at < 0)
        return -EINVAL;
    struct fsctx *c = ctx_of(fd);
    if (!c)
        return fd_get(fd) ? -EINVAL : -EBADF;
    if (c->phase != CTX_MADE)
        return c->phase == CTX_MOUNTED ? -EBUSY : -EINVAL;
    struct mount *m = c->anon;
    m->flags = attr_flags(attr) | at | (c->ro ? MNT_RDONLY : 0);
    long r = tree_fd(m, m->root, 1, flags & FSMOUNT_CLOEXEC);
    if (r >= 0) {
        c->made_dev = m->root->sb ? 0 : m->root->dev;
        c->anon = 0;                    /* the descriptor's now */
        c->phase = CTX_MOUNTED;
    }
    return r;
}

long sys_open_tree(long dfd, uint64_t path, unsigned flags)
{
    if (flags & ~(unsigned)(OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC | AT_SYMLINK_NOFOLLOW_ | AT_NO_AUTOMOUNT_ |
                            AT_EMPTY_PATH_ | AT_RECURSIVE_))
        return -EINVAL;
    if ((flags & (AT_RECURSIVE_ | OPEN_TREE_CLONE)) == AT_RECURSIVE_)
        return -EINVAL;
    if ((flags & OPEN_TREE_CLONE) && !capable(CAP_SYS_ADMIN))
        return -EPERM;
    struct path p;
    int r = path_at(dfd, path, (int)(flags & (AT_SYMLINK_NOFOLLOW_ | AT_EMPTY_PATH_)), &p);
    if (r < 0)
        return r;
    int cloexec = (flags & OPEN_TREE_CLOEXEC) != 0;
    if (!(flags & OPEN_TREE_CLONE))
        return tree_fd(p.mnt, p.ip, 0, cloexec);        /* (as O_PATH) */
    /* a copy of what is at p (and with AT_RECURSIVE, of the mounts below) */
    uint64_t before = next_seq;
    if (p.mnt->unbindable)
        return -EINVAL;
    struct mount *m = anon_new(p.ip, p.mnt->type, p.mnt->src, p.mnt->flags);
    if (!m)
        return -ENOMEM;
    m->group = p.mnt->group;            /* (a clone of a shared mount: its peer, as a bind) */
    m->master = p.mnt->master;
    if ((flags & AT_RECURSIVE_) && (r = copy_below(p.mnt, p.ip, m, before)) < 0) {
        detach_tree(m);
        return r;
    }
    long fd = tree_fd(m, p.ip, 1, cloexec);
    if (fd < 0)
        detach_tree(m);
    return fd;
}

long sys_move_mount(long fdfd, uint64_t fpath, long tdfd, uint64_t tpath, unsigned flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (landlock_mount() < 0)           /* (Landlock: the mount tree stays as the rules saw it) */
        return -EPERM;
    if (flags & ~(unsigned)(MOVE_MOUNT_F_SYMLINKS | MOVE_MOUNT_F_AUTOMOUNTS | MOVE_MOUNT_F_EMPTY_PATH |
                            MOVE_MOUNT_T_SYMLINKS | MOVE_MOUNT_T_AUTOMOUNTS | MOVE_MOUNT_T_EMPTY_PATH))
        return -EINVAL;
    struct path from, to;
    int r = path_at(fdfd, fpath, ((flags & MOVE_MOUNT_F_SYMLINKS) ? 0 : AT_SYMLINK_NOFOLLOW_) |
                                     ((flags & MOVE_MOUNT_F_EMPTY_PATH) ? AT_EMPTY_PATH_ : 0), &from);
    if (r < 0)
        return r;
    if ((r = path_at(tdfd, tpath, ((flags & MOVE_MOUNT_T_SYMLINKS) ? 0 : AT_SYMLINK_NOFOLLOW_) |
                                      ((flags & MOVE_MOUNT_T_EMPTY_PATH) ? AT_EMPTY_PATH_ : 0), &to)) < 0)
        return r;
    struct mount *m = from.mnt;
    if (!m || from.ip != m->root)
        return -EINVAL;                 /* (the root of a mount) */
    if (!to.mnt || to.mnt->ns != cur_ns())
        return -EINVAL;                 /* (somewhere in the caller's namespace) */
    if (!anon(m)) {
        if (m->parent == m || m->ns != cur_ns())
            return -EINVAL;
        if (((to.ip->mode & S_IFMT) == S_IFDIR) != ((m->root->mode & S_IFMT) == S_IFDIR))
            return -ENOTDIR;
        if ((m->root->mode & S_IFMT) != S_IFDIR) {      /* a file mounted on a file */
            if (to.mnt == m || beneath(to.mnt, m) || m->parent->group)
                return -EINVAL;
            m->where->mountpoint--;
            m->parent = to.mnt;
            m->where = to.ip;
            to.ip->mountpoint++;
            resequence(m);
            return propagate_mount(to.mnt, m);
        }
        return move(m, to);
    }
    /* a tree on nothing: put there, into the namespace */
    if (((to.ip->mode & S_IFMT) == S_IFDIR) != ((m->root->mode & S_IFMT) == S_IFDIR))
        return -ENOTDIR;
    if (to.mnt == m || beneath(to.mnt, m))
        return -ELOOP;
    m->root->mountpoint--;
    m->parent = to.mnt;
    m->where = to.ip;
    to.ip->mountpoint++;
    for (struct mount *c = mounts; c; c = c->next)
        if (c == m || beneath(c, m))
            c->ns = to.mnt->ns;
    resequence(m);
    return propagate_mount(to.mnt, m);
}

struct mount_attr {
    uint64_t attr_set, attr_clr, propagation, userns_fd;
};

long sys_mount_setattr(long dfd, uint64_t path, unsigned flags, unsigned long uattr, uint64_t size)
{
    if (flags & ~(unsigned)(AT_EMPTY_PATH_ | AT_SYMLINK_NOFOLLOW_ | AT_RECURSIVE_ | AT_NO_AUTOMOUNT_))
        return -EINVAL;
    if (size < sizeof(struct mount_attr) || size > PAGE_SIZE)
        return -EINVAL;
    uint8_t *ua = kmalloc(size);        /* (copied in once, whole) */
    if (!ua)
        return -ENOMEM;
    if (copy_from_user(ua, uattr, size)) {
        kfree(ua);
        return -EFAULT;
    }
    struct mount_attr a;
    memcpy(&a, ua, sizeof a);
    int big = 0;
    for (uint64_t i = sizeof a; i < size; i++)
        big |= ua[i];
    kfree(ua);
    if (big)
        return -E2BIG;                  /* (fields of a later kernel, set) */
    if (((a.attr_set | a.attr_clr) & ~(uint64_t)MOUNT_ATTR_VALID) || ((a.attr_set | a.attr_clr) & MOUNT_ATTR_IDMAP))
        return -EINVAL;
    if (a.propagation && a.propagation != MS_PRIVATE && a.propagation != MS_SHARED &&
        a.propagation != MS_SLAVE && a.propagation != MS_UNBINDABLE)
        return -EINVAL;
    /* the access time: set only together with clearing MOUNT_ATTR__ATIME */
    int at = -1;
    if ((a.attr_clr & MOUNT_ATTR__ATIME) == MOUNT_ATTR__ATIME) {
        if ((at = atime_flags(a.attr_set)) < 0)
            return -EINVAL;
    } else if ((a.attr_clr & MOUNT_ATTR__ATIME) || (a.attr_set & MOUNT_ATTR__ATIME)) {
        return -EINVAL;
    }
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    struct path p;
    int r = path_at(dfd, path, (int)(flags & (AT_EMPTY_PATH_ | AT_SYMLINK_NOFOLLOW_)), &p);
    if (r < 0)
        return r;
    struct mount *m = p.mnt;
    if (!m || p.ip != m->root)
        return -EINVAL;
    if (m->ns != cur_ns() && !anon(m))
        return -EINVAL;
    if (a.propagation && (r = set_prop(m, a.propagation, (flags & AT_RECURSIVE_) != 0)) < 0)
        return r;
    int set = attr_flags(a.attr_set), clr = attr_flags(a.attr_clr);
    for (struct mount *c = mounts; c; c = c->next) {
        if (c != m && !((flags & AT_RECURSIVE_) && beneath(c, m)))
            continue;
        int f = (c->flags & ~clr) | set;
        if (at >= 0)
            f = (f & ~MNT_ATIME) | at;
        c->flags = f;
    }
    changed(&mount_changes);
    return 0;
}

/* ---- statmount, listmount: the mount table by unique ids (util-linux's
   libmount and libfuse use them where there, /proc/self/mountinfo else).
   A mount's unique id: 2^31 + its id (ids are never reused); its
   namespace's id: the namespace's inode number. Only the caller's
   namespace; propagation as mountinfo shows it (ticket 0078) ---- */

#define MNT_UNIQUE_BASE  (1ull << 31)
#define LSMT_ROOT_       0xffffffffffffffffull
#define LISTMOUNT_REVERSE_ 1
#define SM_SB_BASIC      0x0001u
#define SM_MNT_BASIC     0x0002u
#define SM_PROPAGATE     0x0004u
#define SM_MNT_ROOT      0x0008u
#define SM_MNT_POINT     0x0010u
#define SM_FS_TYPE       0x0020u
#define SM_MNT_NS_ID     0x0040u
#define SM_SB_SOURCE     0x0200u
#define SM_SUPPORTED     0x1000u
#define SM_OURS          (SM_SB_BASIC | SM_MNT_BASIC | SM_PROPAGATE | SM_MNT_ROOT | SM_MNT_POINT | \
                          SM_FS_TYPE | SM_MNT_NS_ID | SM_SB_SOURCE | SM_SUPPORTED)

struct mnt_id_req_k {
    uint32_t size, mnt_ns_fd;
    uint64_t mnt_id, param, mnt_ns_id;
};

/* Linux's struct statmount: 512 bytes, then the strings */
struct statmount_k {
    uint32_t size, mnt_opts;
    uint64_t mask;
    uint32_t sb_dev_major, sb_dev_minor;
    uint64_t sb_magic;
    uint32_t sb_flags, fs_type;
    uint64_t mnt_id, mnt_parent_id;
    uint32_t mnt_id_old, mnt_parent_id_old;
    uint64_t mnt_attr, mnt_propagation, mnt_peer_group, mnt_master, propagate_from;
    uint32_t mnt_root, mnt_point;
    uint64_t mnt_ns_id;
    uint32_t fs_subtype, sb_source, opt_num, opt_array, opt_sec_num, opt_sec_array;
    uint64_t supported_mask;
    uint32_t mnt_uidmap_num, mnt_uidmap, mnt_gidmap_num, mnt_gidmap;
    uint64_t spare2[43];
};
_Static_assert(sizeof(struct statmount_k) == 512, "struct statmount is 512 bytes");

static uint64_t unique_id(struct mount *m)
{
    return MNT_UNIQUE_BASE + (uint64_t)m->id;
}

static long take_mnt_id_req(uint64_t u, struct mnt_id_req_k *r)
{
    uint32_t size;
    if (copy_from_user(&size, u, 4))
        return -EFAULT;
    if (size > PAGE_SIZE)
        return -E2BIG;
    if (size < 24)
        return -EINVAL;
    memset(r, 0, sizeof *r);
    if (copy_from_user(r, u, size < sizeof *r ? size : sizeof *r))
        return -EFAULT;
    for (uint32_t i = sizeof *r; i < size; i++) {   /* (a newer struct: its extra bytes 0) */
        uint8_t c;
        if (copy_from_user(&c, u + i, 1))
            return -EFAULT;
        if (c)
            return -E2BIG;
    }
    if (r->mnt_ns_fd && r->mnt_ns_id)
        return -EINVAL;
    if (r->mnt_ns_fd)
        return -EINVAL;                 /* (another namespace by descriptor: not here) */
    if (r->mnt_id <= MNT_UNIQUE_BASE)
        return -EINVAL;
    if (r->mnt_ns_id && r->mnt_ns_id != cur_ns()->inode.ino)
        return -ENOENT;                 /* (only the caller's namespace) */
    return 0;
}

static struct mount *by_unique(uint64_t id)
{
    for (struct mount *m = mounts; m; m = m->next)
        if (m->ns == cur_ns() && unique_id(m) == id)
            return m;
    return 0;
}

/* (a string appended to the strings part; "" leaves it unset) */
static int sm_string(char *strs, uint32_t *len, uint32_t room, uint32_t *off, uint64_t *mask,
                     uint32_t flag, const char *s)
{
    size_t n = strlen(s);
    if (!n)
        return 0;
    if (*len == 0)
        strs[(*len)++] = 0;             /* (the empty string, for offsets not set) */
    if (sizeof(struct statmount_k) + *len + n + 1 >= room || *len + n + 1 > 3 * 256)
        return -EOVERFLOW;
    *off = *len;
    memcpy(strs + *len, s, n + 1);
    *len += (uint32_t)n + 1;
    *mask |= flag;
    return 0;
}

long sys_statmount(uint64_t ureq, uint64_t ubuf, uint64_t bufsize, unsigned flags)
{
    if (flags)
        return -EINVAL;                 /* (STATMOUNT_BY_FD: not here) */
    struct mnt_id_req_k req;
    long e = take_mnt_id_req(ureq, &req);
    if (e < 0)
        return e;
    if (!uvm_range_ok(current, ubuf, bufsize))
        return -EFAULT;
    uint64_t want = req.param;
    if ((want & (SM_MNT_ROOT | SM_MNT_POINT | SM_FS_TYPE | SM_SB_SOURCE | 0x80 | 0x100 | 0x400 | 0x800 |
                 0x2000 | 0x4000)) && bufsize <= sizeof(struct statmount_k))
        return -EOVERFLOW;
    struct mount *m = by_unique(req.mnt_id);
    if (!m)
        return -ENOENT;
    struct statmount_k *sm = kzalloc(sizeof *sm + 3 * 256);
    if (!sm)
        return -ENOMEM;
    char *strs = (char *)(sm + 1);
    uint32_t len = 0;
    if (want & SM_SB_BASIC) {
        sm->mask |= SM_SB_BASIC;
        sm->sb_dev_major = (m->root->dev >> 8) & 0xFFF;
        sm->sb_dev_minor = m->root->dev & 0xFF;
        sm->sb_magic = (uint64_t)types[m->type].magic;
        sm->sb_flags = ext2_of(m) && ext2_readonly(ext2_of(m)) ? 1 : 0;    /* SB_RDONLY */
    }
    if (want & SM_MNT_BASIC) {
        sm->mask |= SM_MNT_BASIC;
        sm->mnt_id = unique_id(m);
        sm->mnt_parent_id = unique_id(m->parent);
        sm->mnt_id_old = (uint32_t)m->id;
        sm->mnt_parent_id_old = (uint32_t)m->parent->id;
        int f = m->flags;
        sm->mnt_attr = (f & MNT_RDONLY ? MOUNT_ATTR_RDONLY : 0) | (f & MNT_NOSUID ? MOUNT_ATTR_NOSUID : 0) |
                       (f & MNT_NODEV ? MOUNT_ATTR_NODEV : 0) | (f & MNT_NOEXEC ? MOUNT_ATTR_NOEXEC : 0) |
                       (f & MNT_NOATIME ? MOUNT_ATTR_NOATIME : f & MNT_RELATIME ? MOUNT_ATTR_RELATIME
                                                                               : MOUNT_ATTR_STRICTATIME) |
                       (f & MNT_NODIRATIME ? MOUNT_ATTR_NODIRATIME : 0) |
                       (f & MNT_NOSYMFOLLOW ? MOUNT_ATTR_NOSYMFOLLOW : 0);
        sm->mnt_propagation = m->unbindable ? MS_UNBINDABLE :
                              (m->group ? MS_SHARED : 0) | (m->master ? MS_SLAVE : 0);
        if (!sm->mnt_propagation)
            sm->mnt_propagation = MS_PRIVATE;
        sm->mnt_peer_group = (uint64_t)m->group;
        sm->mnt_master = (uint64_t)m->master;
    }
    if (want & SM_PROPAGATE)
        sm->mask |= SM_PROPAGATE;           /* (from nowhere: 0) */
    char s[256];
    e = 0;
    if (!e && (want & SM_FS_TYPE))
        e = sm_string(strs, &len, (uint32_t)(bufsize < 0xFFFFFFFF ? bufsize : 0xFFFFFFFF), &sm->fs_type,
                      &sm->mask, SM_FS_TYPE, types[m->type].name);
    if (!e && (want & SM_MNT_ROOT)) {
        if (fs_inner_path(m->root, s, sizeof s) < 0)
            ksnprintf(s, sizeof s, "/");
        e = sm_string(strs, &len, (uint32_t)(bufsize < 0xFFFFFFFF ? bufsize : 0xFFFFFFFF), &sm->mnt_root,
                      &sm->mask, SM_MNT_ROOT, s);
    }
    if (!e && (want & SM_MNT_POINT)) {
        mount_point(m, s, sizeof s);
        e = sm_string(strs, &len, (uint32_t)(bufsize < 0xFFFFFFFF ? bufsize : 0xFFFFFFFF), &sm->mnt_point,
                      &sm->mask, SM_MNT_POINT, s);
    }
    if (!e && (want & SM_SB_SOURCE))
        e = sm_string(strs, &len, (uint32_t)(bufsize < 0xFFFFFFFF ? bufsize : 0xFFFFFFFF), &sm->sb_source,
                      &sm->mask, SM_SB_SOURCE, m->src);
    if (!e && (want & SM_MNT_NS_ID)) {
        sm->mask |= SM_MNT_NS_ID;
        sm->mnt_ns_id = cur_ns()->inode.ino;
    }
    if (!e && (want & SM_SUPPORTED)) {
        sm->mask |= SM_SUPPORTED;
        sm->supported_mask = SM_OURS;
    }
    if (!e) {
        uint64_t head = bufsize < sizeof *sm ? bufsize : sizeof *sm;
        sm->size = (uint32_t)(head + len);
        if ((len && copy_to_user(ubuf + sizeof *sm, strs, len)) || copy_to_user(ubuf, sm, head))
            e = -EFAULT;
    }
    kfree(sm);
    return e;
}

/* is m beneath top (or top itself), by its parents? */
static int mnt_beneath(struct mount *m, struct mount *top)
{
    for (int depth = 0; depth < 1000; depth++) {
        if (m == top)
            return 1;
        if (m->parent == m)
            return 0;
        m = m->parent;
    }
    return 0;
}

long sys_listmount(uint64_t ureq, uint64_t uids, uint64_t nr, unsigned flags)
{
    if (flags & ~(unsigned)LISTMOUNT_REVERSE_)
        return -EINVAL;
    if (nr > 1000000)
        return -EOVERFLOW;
    if (!uvm_range_ok(current, uids, nr * 8))
        return -EFAULT;
    struct mnt_id_req_k req;
    long e = take_mnt_id_req(ureq, &req);
    if (e < 0)
        return e;
    struct mount *top;
    if (req.mnt_id == LSMT_ROOT_) {
        top = current->root.ip && current->root.mnt ? current->root.mnt : ns_root();
    } else if (!(top = by_unique(req.mnt_id))) {
        return -ENOENT;
    }
    int rev = flags & LISTMOUNT_REVERSE_;
    uint64_t last = req.param;
    long got = 0;
    while ((uint64_t)got < nr) {
        /* the next unique id after last (before it, reversed) beneath top */
        struct mount *best = 0;
        for (struct mount *m = mounts; m; m = m->next) {
            if (m->ns != cur_ns() || unique_id(m) == req.mnt_id || !mnt_beneath(m, top))
                continue;
            uint64_t id = unique_id(m);
            if (last && (rev ? id >= last : id <= last))
                continue;
            if (!best || (rev ? id > unique_id(best) : id < unique_id(best)))
                best = m;
        }
        if (!best)
            break;
        last = unique_id(best);
        if (copy_to_user(uids + (uint64_t)got * 8, &last, 8))
            return -EFAULT;
        got++;
    }
    return got;
}

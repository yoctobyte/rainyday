/* Gibux: the mount table; mount, umount, chroot, sync, statfs.
   The kernel starts on a RAM filesystem (rootfs) with devtmpfs on /dev,
   devpts on /dev/pts and proc on /proc, each a RAM filesystem of its own.
   tmpfs makes a new one; ext2 mounts the one disk. Any of them can be moved
   (MS_MOVE), also onto "/", which is how an initramfs hands over to a disk
   (switch_root) and how root= boots from one. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../dev/blk.h"
#include "../mm.h"
#include "../panic.h"

#define MS_RDONLY  1
#define MS_REMOUNT 32
#define MS_BIND    4096
#define MS_MOVE    8192
#define MNT_FORCE  1
#define MNT_DETACH 2

int ext2_mount(int readonly, struct inode **root);
int ext2_umount(int force);
const char *ext2_kind(void);
int ext2_readonly(void);
int ext2_statfs(uint64_t *bsize, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                uint64_t *ffree);

enum { K_EXT2 = 1, K_PROC, K_DEVTMPFS, K_DEVPTS, K_TMPFS, K_SYSFS, K_MQUEUE };

static const struct {
    const char *name;
    int kind;
    int64_t magic;
} types[] = {
    { "ext2", K_EXT2, 0xEF53 }, { "ext3", K_EXT2, 0xEF53 }, { "ext4", K_EXT2, 0xEF53 },
    { "proc", K_PROC, 0x9FA0 }, { "devtmpfs", K_DEVTMPFS, 0x01021994 },
    { "devpts", K_DEVPTS, 0x1CD1 }, { "tmpfs", K_TMPFS, 0x01021994 },
    { "ramfs", K_TMPFS, 0x858458F6 }, { "sysfs", K_SYSFS, 0x62656572 },
    { "mqueue", K_MQUEUE, 0x19800202 },
};
#define NTYPES (sizeof types / sizeof types[0])

#define NMOUNT 32
static struct mount {
    int used;
    uint64_t seq;                       /* mount order, for /proc/mounts */
    int type;                           /* index into types[] */
    int ro;
    char src[64];
    struct inode *root;                 /* covers its mount point while mounted */
} mounts[NMOUNT];

/* the kernel's own filesystems: they exist from boot, mounted or not */
static struct inode *devroot, *ptsroot, *procroot, *sysroot;

struct inode *mount_devroot(void)  { return devroot; }
struct inode *mount_ptsroot(void)  { return ptsroot; }
struct inode *mount_procroot(void) { return procroot; }
struct inode *mount_sysroot(void)  { return sysroot; }

static uint64_t next_seq = 1;

static int type_of(const char *name)
{
    for (unsigned i = 0; i < NTYPES; i++)
        if (strcmp(types[i].name, name) == 0)
            return (int)i;
    return -1;
}

static struct mount *mount_of_root(struct inode *root)
{
    for (int i = 0; i < NMOUNT; i++)
        if (mounts[i].used && mounts[i].root == root)
            return &mounts[i];
    return 0;
}

/* the mount a file is on: same superblock and device number as its root */
static struct mount *mount_of(struct inode *ip)
{
    for (int i = 0; i < NMOUNT; i++)
        if (mounts[i].used && mounts[i].root->sb == ip->sb && mounts[i].root->dev == ip->dev)
            return &mounts[i];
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
    struct mount *m = mount_of(ip);     /* (ramfs, as such, keeps none) */
    return !m || ((types[m->type].kind == K_TMPFS || types[m->type].kind == K_DEVTMPFS) &&
                  types[m->type].magic != 0x858458F6);
}

static int attach(struct inode *where, struct inode *root, int type, const char *src, int ro)
{
    struct mount *m = 0;
    for (int i = 0; i < NMOUNT && !m; i++)
        if (!mounts[i].used)
            m = &mounts[i];
    if (!m)
        return -ENOMEM;
    int r = fs_mount(where, root);
    if (r < 0)
        return r;
    m->used = 1;
    m->seq = next_seq++;
    m->type = type;
    m->ro = ro;
    m->root = root;
    ksnprintf(m->src, sizeof m->src, "%s", src);
    return 0;
}

/* boot: dev, proc and tmp on the RAM root, with the kernel's filesystems */
void mount_init(void)
{
    struct inode *rootfs = fs_rootfs(), *ip;
    fs_create(rootfs, "dev", S_IFDIR | 0755, &ip);
    fs_create(rootfs, "proc", S_IFDIR | 0555, &ip);
    fs_create(rootfs, "tmp", S_IFDIR | 01777, &ip);
    devroot = fs_instance();
    ptsroot = fs_instance();
    procroot = fs_instance();
    sysroot = fs_instance();            /* mounted by init, as on Linux */
    if (!devroot || !ptsroot || !procroot || !sysroot)
        panic("mount: out of memory");
    procroot->mode = S_IFDIR | 0555;
    sysroot->mode = S_IFDIR | 0555;
    mqueue_init();
    fs_create(devroot, "pts", S_IFDIR | 0755, &ip);
    if (fs_lookup(rootfs, "dev", &ip) < 0 || attach(ip, devroot, type_of("devtmpfs"), "devtmpfs", 0) < 0 ||
        fs_lookup(devroot, "pts", &ip) < 0 || attach(ip, ptsroot, type_of("devpts"), "devpts", 0) < 0 ||
        fs_lookup(rootfs, "proc", &ip) < 0 || attach(ip, procroot, type_of("proc"), "proc", 0) < 0)
        panic("mount: cannot mount /dev, /dev/pts and /proc");
}

static void resequence(struct mount *m);

static void detach(struct mount *m)
{
    fs_umount(m->root);
    m->used = 0;
}

static int move(struct mount *m, struct inode *where)
{
    if (fs_is_ancestor(m->root, where))
        return -EINVAL;                 /* into itself */
    struct inode *old = m->root->covers;
    fs_umount(m->root);
    int r = fs_mount(where, m->root);
    if (r < 0) {
        fs_mount(old, m->root);
        return r;
    }
    resequence(m);
    return 0;
}

/* m listed anew: after what is there, before what is on it */
static void resequence(struct mount *m)
{
    m->seq = next_seq++;
    uint64_t base = m->seq;
    for (uint64_t after = 0;;) {
        struct mount *n = 0;
        for (int i = 0; i < NMOUNT; i++)
            if (mounts[i].used && &mounts[i] != m && mounts[i].root->covers &&
                mounts[i].seq > after && mounts[i].seq <= base &&
                fs_is_ancestor(m->root, mounts[i].root->covers) && (!n || mounts[i].seq < n->seq))
                n = &mounts[i];
        if (!n)
            break;
        after = n->seq;
        n->seq = next_seq++;
    }
}

/* root=: the disk's ext2 filesystem becomes "/", devtmpfs moves onto its /dev
   (as Linux does with DEVTMPFS_MOUNT); init mounts proc and the rest. */
int mount_root(const char *src, int ro)
{
    if (strcmp(src, "/dev/vda") != 0 || !blk_present()) {
        kprintf("gibux: root=%s: no such disk\n", src);
        return -ENXIO;
    }
    struct inode *root;
    int r = ext2_mount(ro, &root);
    if (r < 0) {
        kprintf("gibux: root=%s: cannot mount (error %d)\n", src, -r);
        return r;
    }
    ro = ro || ext2_readonly();
    r = attach(fs_rootfs(), root, type_of(ext2_kind()), src, ro);
    if (r < 0) {
        ext2_umount(1);
        return r;
    }
    struct inode *ip;
    detach(mount_of_root(procroot));
    struct mount *dev = mount_of_root(devroot);
    if (fs_lookup(root, "dev", &ip) == 0 && (ip->mode & S_IFMT) == S_IFDIR)
        move(dev, ip);
    else
        detach(mount_of_root(ptsroot)), detach(dev);
    kprintf("gibux: root is %s (%s%s)\n", src, ext2_kind(), ro ? ", read-only" : "");
    return 0;
}

static int ustr(uint64_t va, size_t max)
{
    return va && uvm_string_ok(current, va, max);
}

/* something under root in use: a working directory, a root, an open file,
   or another mount */
static int busy(struct inode *root)
{
    for (int i = 0; i < NMOUNT; i++)
        if (mounts[i].used && mounts[i].root != root && mounts[i].root->covers &&
            fs_is_ancestor(root, mounts[i].root->covers))
            return 1;
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED)
            continue;
        if ((p->cwd && fs_is_ancestor(root, p->cwd)) || (p->root && fs_is_ancestor(root, p->root)))
            return 1;
        if (!p->fdt)
            continue;
        for (int fd = 0; fd < NFILE; fd++) {
            struct file *f = p->fdt->files[fd];
            struct inode *ip = f && f->kind != FILE_MQUEUE ? f->inode : 0;  /* (the kernel's mount) */
            if (!ip || ip->sb != root->sb || ip->dev != root->dev)
                continue;
            if ((ip->mode & S_IFMT) == S_IFDIR ? fs_is_ancestor(root, ip) : 1)
                return 1;
        }
    }
    return 0;
}

long sys_mount(uint64_t src, uint64_t target, uint64_t type, uint64_t flags, uint64_t data)
{
    (void)data;
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (!ustr(target, 4096))
        return -EFAULT;
    struct inode *where;
    int r = fs_lookup(current->cwd, (const char *)target, &where);
    if (r < 0)
        return r;
    if ((where->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if (flags & MS_REMOUNT) {
        struct mount *m = mount_of_root(where);
        if (!m)
            return -EINVAL;
        return 0;                       /* options stay as they were */
    }
    if (!ustr(src, 4096))
        return -EFAULT;
    if (flags & MS_MOVE) {
        struct inode *from;
        if ((r = fs_lookup(current->cwd, (const char *)src, &from)) < 0)
            return r;
        struct mount *m = mount_of_root(from);
        if (!m)
            return -EINVAL;
        return move(m, where);
    }
    if (flags & MS_BIND)
        return -EINVAL;                 /* a directory is mounted in one place only */
    if (!ustr(type, 64))
        return -EFAULT;
    int t = type_of((const char *)type);
    if (t < 0)
        return -ENODEV;
    int ro = (flags & MS_RDONLY) != 0;
    struct inode *root;
    switch (types[t].kind) {
    case K_EXT2: {
        struct inode *dev;
        if ((r = fs_lookup(current->cwd, (const char *)src, &dev)) < 0)
            return r;
        if ((dev->mode & S_IFMT) != S_IFBLK)
            return -ENOTBLK;
        if (dev->rdev != DEV_VDA || !blk_present())
            return -ENXIO;
        if ((r = ext2_mount(ro, &root)) < 0)
            return r;
        if ((r = attach(where, root, t, (const char *)src, ro || ext2_readonly())) < 0)
            ext2_umount(1);
        return r;
    }
    case K_TMPFS:
        root = fs_instance();
        if (!root)
            return -ENOMEM;
        root->mode = S_IFDIR | 01777;
        return attach(where, root, t, (const char *)src, ro);
    default:
        root = types[t].kind == K_PROC ? procroot : types[t].kind == K_DEVPTS ? ptsroot :
               types[t].kind == K_SYSFS ? sysroot : types[t].kind == K_MQUEUE ? mqueue_root() : devroot;
        if (where == root)
            return 0;                   /* already there */
        if (root->covers)
            return -EBUSY;              /* mounted elsewhere: move it instead */
        return attach(where, root, t, (const char *)src, ro);
    }
}

long sys_umount(uint64_t target, int flags)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (!ustr(target, 4096))
        return -EFAULT;
    struct inode *ip;
    int r = fs_lookup(current->cwd, (const char *)target, &ip);
    if (r < 0)
        return r;
    struct mount *m = mount_of_root(ip);
    if (!m || !ip->covers)
        return -EINVAL;
    int force = flags & (MNT_FORCE | MNT_DETACH);
    if (!force && busy(ip))
        return -EBUSY;
    if (types[m->type].kind == K_EXT2 && (r = ext2_umount(force)) < 0)
        return r;
    detach(m);
    /* a tmpfs's contents go with it; open files keep their inodes */
    return 0;
}

/* pivot_root: the mount at new_root becomes the caller's root, where the
   root's mount was; that one moves to put_old, at or under new_root.
   Processes whose root or working directory was the old root follow.
   As on Linux, the initial RAM root is not a mount and cannot be
   pivoted (switch_root is for that). */
long sys_pivot_root(uint64_t unew, uint64_t uold)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (!ustr(unew, 4096) || !ustr(uold, 4096))
        return -EFAULT;
    struct inode *nroot, *put_old;
    int r;
    if ((r = fs_lookup(current->cwd, (const char *)unew, &nroot)) < 0 ||
        (r = fs_lookup(current->cwd, (const char *)uold, &put_old)) < 0)
        return r;
    if ((nroot->mode & S_IFMT) != S_IFDIR || (put_old->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    struct inode *root = current->root ? current->root : fs_rootfs();
    while (root->mounted)
        root = root->mounted;
    /* Linux's checks, in its order: nothing on the root's own mount */
    struct mount *old = mount_of_root(root), *nm = mount_of_root(nroot);
    struct mount *on_new = mount_of(nroot), *on_old = mount_of(put_old);
    if (old && (on_new == old || on_old == old))
        return -EBUSY;
    if (!old || !root->covers)
        return -EINVAL;                 /* the root is not a mount */
    if (!nm || !nroot->covers)
        return -EINVAL;                 /* nor is new_root */
    if (put_old->mounted || !fs_is_ancestor(nroot, put_old))
        return -EINVAL;                 /* put_old: under new_root */
    if (!fs_is_ancestor(root, nroot))
        return -EINVAL;                 /* new_root: reachable from the root */
    struct inode *where = root->covers;
    fs_umount(nroot);
    fs_umount(root);
    if ((r = fs_mount(where, nroot)) < 0 || (r = fs_mount(put_old, root)) < 0)
        return r;
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &procs[i];
        if (p->state == P_UNUSED)
            continue;
        if (p->root == root)
            p->root = nroot;
        if (p->cwd == root)
            p->cwd = nroot;
    }
    nm->seq = old->seq;                 /* first, where the root was */
    resequence(old);
    return 0;
}

long sys_chroot(uint64_t path)
{
    if (!capable(CAP_SYS_CHROOT))
        return -EPERM;
    if (!ustr(path, 4096))
        return -EFAULT;
    struct inode *ip;
    int r = fs_lookup(current->cwd, (const char *)path, &ip);
    if (r < 0)
        return r;
    if ((ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    current->root = ip;
    return 0;
}

long sys_sync(void)
{
    /* what shared mappings changed, then every dirty block */
    for (int i = 0; i < NPROC; i++)
        if (procs[i].state != P_UNUSED && procs[i].mm)
            uvm_writeback(procs[i].mm, 0, USER_TOP);
    return bsync();
}

/* at power off: write everything and mark the filesystem clean */
void mount_shutdown(void)
{
    sys_sync();
    for (int i = 0; i < NMOUNT; i++)
        if (mounts[i].used && types[mounts[i].type].kind == K_EXT2) {
            ext2_umount(1);
            mounts[i].used = 0;
        }
}

/* /proc/mounts: what is mounted where, as the reader sees it */
int mount_describe(char *buf, size_t n)
{
    if (n == 0)
        return 0;
    int len = ksnprintf(buf, n, "rootfs / rootfs rw 0 0\n");
    for (uint64_t after = 0; len < (int)n; ) {
        struct mount *m = 0;            /* the next in mount order */
        for (int i = 0; i < NMOUNT; i++)
            if (mounts[i].used && mounts[i].root->covers && mounts[i].seq > after &&
                (!m || mounts[i].seq < m->seq))
                m = &mounts[i];
        if (!m)
            break;
        after = m->seq;
        char dir[256];
        if (fs_path(m->root, dir, sizeof dir) < 0)
            ksnprintf(dir, sizeof dir, "?");
        len += ksnprintf(buf + len, n - (size_t)len, "%s %s %s %s 0 0\n", m->src, dir,
                         types[m->type].name, m->ro ? "ro" : "rw");
    }
    return len < (int)n ? len : (int)n - 1;
}

struct statfs_k {
    int64_t f_type, f_bsize;
    uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    int32_t f_fsid[2];
    int64_t f_namelen, f_frsize, f_flags, f_spare[4];
};

/* statfs for a file on a mounted filesystem; 0 for the RAM root's */
int mount_statfs(struct inode *ip, void *out)
{
    struct mount *m = mount_of(ip);
    if (!m)
        return 0;
    struct statfs_k *st = out;
    memset(st, 0, sizeof *st);
    st->f_type = types[m->type].magic;
    st->f_namelen = 255;
    st->f_flags = m->ro ? 1 : 0;
    st->f_fsid[0] = (int32_t)ip->dev;
    if (types[m->type].kind == K_EXT2) {
        uint64_t bsize, blocks, bfree, files, ffree;
        if (ext2_statfs(&bsize, &blocks, &bfree, &files, &ffree) < 0)
            return 0;
        st->f_bsize = st->f_frsize = (int64_t)bsize;
        st->f_blocks = blocks;
        st->f_bfree = st->f_bavail = bfree;
        st->f_files = files;
        st->f_ffree = ffree;
    } else {
        st->f_bsize = st->f_frsize = PAGE_SIZE;
        if (types[m->type].kind == K_TMPFS || types[m->type].kind == K_DEVTMPFS) {
            st->f_blocks = frames_total();
            st->f_bfree = st->f_bavail = frames_free();
        }
    }
    return 1;
}

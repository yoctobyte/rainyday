/* Rainyday: the RAM filesystem. Directories hold a list of entries; regular
   files hold an array of physical frames. Errors are negative errno values. */
#include "../fs.h"
#include "../memcg.h"
#include "../mm.h"
#include "../kmalloc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../proc.h"
#include "../cred.h"
#include "../cgroup.h"
#include "../bpfdev.h"
#include "autofs.h"
#include "../fuse.h"

static int dotname(const char *name, size_t len);

#define NAME_MAX 255

static struct dentry **dir_slot(struct inode *dir, const char *name, size_t len);
static int dir_add(struct inode *dir, const char *name, size_t len, struct inode *ip);
static struct inode *root;            /* the first RAM filesystem: rootfs */
static uint64_t next_ino = 1;
static uint32_t next_dev = 1;           /* each RAM filesystem has its own st_dev */

static struct inode *inode_new(uint32_t mode, uint32_t dev)
{
    struct inode *ip = kzalloc(sizeof *ip);
    if (!ip)
        return 0;
    ip->ino = next_ino++;
    ip->heap = 1;
    ip->mode = mode;
    ip->nlink = (mode & S_IFMT) == S_IFDIR ? 2 : 1;    /* (a directory: its name and its ".") */
    ip->dev = dev;
    fs_stamp(ip, FS_ATIME | FS_MTIME | FS_CTIME);
    return ip;
}

/* lseek's SEEK_DATA (hole 0) and SEEK_HOLE (hole 1): a RAM file's holes
   are its pages never written (or punched); a disk's by its own map;
   anything else all data, with the hole at its end (Linux's generic
   answer). Past the end: -ENXIO. */
int64_t fs_seek_data(struct inode *ip, uint64_t off, int hole)
{
    if (off >= ip->size)
        return -ENXIO;
    if (ip->ops)
        return ip->ops->seek_data ? ip->ops->seek_data(ip, off, hole) : hole ? (int64_t)ip->size : (int64_t)off;
    if ((ip->mode & S_IFMT) != S_IFREG || ip->gen || ip->rw || ip->rom)
        return hole ? (int64_t)ip->size : (int64_t)off;
    uint64_t pg = off / PAGE_SIZE;
    for (; pg * PAGE_SIZE < ip->size; pg++) {
        int present = pg < ip->npages && ip->pages[pg];
        if (present != hole)
            break;
    }
    uint64_t at = pg * PAGE_SIZE > off ? pg * PAGE_SIZE : off;
    if (!hole)
        return at < ip->size ? (int64_t)at : -ENXIO;
    return at < ip->size ? (int64_t)at : (int64_t)ip->size;
}

/* ---- times ---- */

void fs_stamp(struct inode *ip, int what)
{
    int64_t s, ns;
    realtime_now(&s, &ns);
    if (what & FS_ATIME)
        ip->atime = (uint64_t)s, ip->atime_ns = (uint32_t)ns;
    if (what & FS_MTIME)
        ip->mtime = (uint64_t)s, ip->mtime_ns = (uint32_t)ns;
    if (what & FS_CTIME)
        ip->ctime = (uint64_t)s, ip->ctime_ns = (uint32_t)ns;
}

/* a read: the access time moves when it is not after the last change
   or is a day old (Linux's relatime, its default), so reads seldom
   write anything; strict (a strictatime mount): always */
void fs_atime(struct inode *ip, int strict)
{
    int64_t s, ns;
    realtime_now(&s, &ns);
    int64_t a = (int64_t)ip->atime;
    if (strict || a <= (int64_t)ip->mtime || a <= (int64_t)ip->ctime || s - a >= 24 * 3600)
        ip->atime = (uint64_t)s, ip->atime_ns = (uint32_t)ns;
}

/* a file the kernel puts in a RAM directory (cgroup control files),
   whatever the caller's permissions; 0: no memory or the name is taken */
struct inode *fs_kernel_file(struct inode *dir, const char *name, uint32_t mode)
{
    struct inode *ip = inode_new(mode, dir->dev);
    if (!ip)
        return 0;
    if (dir_add(dir, name, strlen(name), ip) < 0) {
        kfree(ip);
        return 0;
    }
    return ip;
}

/* a file in no directory (memfd_create): it lives while it is open */
struct inode *fs_anon_file(uint32_t perm, const char *name)
{
    struct inode *ip = inode_new(S_IFREG | perm, root->dev);
    if (!ip)
        return 0;
    ip->nlink = 0;
    size_t k = strlen(name);
    ip->dname = kmalloc(k + 1);
    if (ip->dname)
        memcpy(ip->dname, name, k + 1);
    return ip;
}

/* an st_dev of its own, for a filesystem not on a disk (fs/fuse.c) */
uint32_t fs_new_dev(void)
{
    if (next_dev == 4)
        next_dev++;                     /* 0:4 is the namespace files' (ns.h's NSFS_DEV), as Linux's nsfs */
    return next_dev++;
}

/* a new, empty RAM filesystem: its root directory, mounted nowhere yet */
struct inode *fs_instance(void)
{
    struct inode *ip = inode_new(S_IFDIR | 0755, fs_new_dev());
    if (ip)
        ip->parent = ip;
    return ip;
}

void fs_init(void)
{
    root = fs_instance();
}

/* the RAM filesystem the kernel started with, under whatever covers it */
struct inode *fs_rootfs(void)
{
    return root;
}

struct path fs_ipath(struct inode *ip)
{
    struct path p = { 0, ip };
    return p;
}

/* "/" for the current process: its chroot, or its namespace's root,
   through anything mounted on it */
struct path fs_root_path(void)
{
    if (current && current->root.ip)
        return mount_down(current->root);
    return mount_ns_root();
}

struct inode *fs_root(void)
{
    return fs_root_path().ip;
}

/* the same place (an inode seen through no particular mount matches any) */
static int same(struct path a, struct path b)
{
    return a.ip == b.ip && (a.mnt == b.mnt || !a.mnt || !b.mnt);
}

static struct dentry *dir_find(struct inode *dir, const char *name, size_t len)
{
    for (struct dentry *d = dir->children; d; d = d->next)
        if (strlen(d->name) == len && memcmp(d->name, name, len) == 0)
            return d;
    return 0;
}

/* name in dir, without following anything */
static int dir_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    if (dir->dyn_lookup)
        return dir->dyn_lookup(dir, name, len, out);
    struct dentry *d = dir_find(dir, name, len);
    if (!d)
        return -ENOENT;
    *out = d->inode;
    return 0;
}

/* getdents's place in a list of children: a number only going up, given
   as an entry is put at the head (from 3: getdents has 0 to 2 for ".",
   ".." and the first child). A listing goes on below the last one it gave,
   whatever went or came meanwhile */
unsigned long dentry_cookie(void)
{
    static unsigned long last = 2;
    return ++last;
}

static int dir_add(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    if (!dir->nlink)
        return -ENOENT;                 /* (removed, but someone is still in it: as Linux) */
    struct dentry *d = kmalloc(sizeof *d);
    char *copy = kmalloc(len + 1);
    if (!d || !copy) {
        kfree(d);
        kfree(copy);
        return -ENOMEM;
    }
    memcpy(copy, name, len);
    copy[len] = 0;
    d->name = copy;
    d->inode = ip;
    d->cookie = dentry_cookie();
    d->next = dir->children;
    dir->children = d;
    if ((ip->mode & S_IFMT) == S_IFDIR)
        ip->parent = dir;
    fs_named(ip, dir);
    return 0;
}

/* ip's name is in dir now (0: in none). A RAM directory counts the inodes
   that point at it: it is not freed before them (an open file's, removed
   with its directory; a file with a name left elsewhere) */
void fs_named(struct inode *ip, struct inode *dir)
{
    struct inode *old = ip->dparent;
    ip->dparent = dir;
    if (ip->ops)
        return;
    if (dir)
        dir->kids++;
    if (old) {
        old->kids--;
        inode_reclaim(old);
    }
}

/* A lookup follows at most MAXSYMLINKS links in all (Linux's 40: ELOOP
   past that, however they nest), and nests at most LINK_NEST deep: a link
   met before the end of the path (or of another link's text) keeps what
   was left of it to go on with. A link's text is copied (kmalloc'd): the
   link may go while a disk is read. */
#define MAXSYMLINKS 40
#define LINK_NEST 8
#define LINK_TEXT 4096

struct linkwalk {
    int count;                          /* links followed */
    int depth;                          /* of saved */
    char *text;                         /* the link text being walked (0: the caller's path) */
    struct { char *text; const char *rest; } saved[LINK_NEST];
};

static void linkwalk_end(struct linkwalk *lw)
{
    kfree(lw->text);
    while (lw->depth > 0)
        kfree(lw->saved[--lw->depth].text);
}

/* the text of link next: a copy, or an error */
static int link_text(struct inode *next, char **out)
{
    char *t = 0;
    if (next->gen) {
        if (!(t = kmalloc(LINK_TEXT)))
            return -ENOMEM;
        long g = next->gen(next, t, LINK_TEXT);
        if (g < 0) {
            kfree(t);
            return (int)g;
        }
        t[LINK_TEXT - 1] = 0;
    } else {
        if (!next->link)
            return -ENOENT;
        if (!(t = kstrdup(next->link)))
            return -ENOMEM;
    }
    if (!*t) {
        kfree(t);
        return -ENOENT;
    }
    *out = t;
    return 0;
}

/* Walk path from cwd (or the root, if absolute). With want_parent, stop at
   the last component: *out is its directory, *last and *last_len the name
   (always in path: a link is not followed there, and links met before it
   end before it). Mounts are crossed: into what is mounted on a directory,
   and by ".." from a mount's root to its mount point. */
#define WALK_NO_XDEV       0x01         /* (openat2's RESOLVE_ flags) */
#define WALK_NO_MAGICLINKS 0x02
#define WALK_NO_SYMLINKS   0x04
#define WALK_BENEATH       0x08
#define WALK_IN_ROOT       0x10

/* is ip root, or below it (by its directories' parents and the mounts)? */
static int under(struct path ip, struct path root)
{
    for (int steps = 0; steps < 4096; steps++) {
        if (same(ip, root))
            return 1;
        struct path up = ip;
        if (mount_up(&up)) {
            ip = up;
            continue;
        }
        if (!ip.ip->parent || ip.ip->parent == ip.ip || mount_is_top(ip))
            return 0;
        ip.ip = ip.ip->parent;
    }
    return 0;
}

/* the current call holds on to p until it ends */
static void walked(struct path p)
{
    if (!current)
        return;
    current->walked[current->nwalked % WALKED] = p;
    if (++current->nwalked == 2 * WALKED)
        current->nwalked = WALKED;
}

static int walk_links(struct path cwd, const char *path, int want_parent, struct linkwalk *lw,
                      struct path *out, const char **last, size_t *last_len)
{
    if (!*path)
        return -ENOENT;
    struct path proot = fs_root_path();
    struct path ip = (*path == '/') ? proot : cwd;
    if (!ip.mnt)
        ip.mnt = mount_find(ip.ip);     /* (none: no mounts crossed) */
    if (*path != '/' && (!current || cwd.ip != current->cwd.ip))
        walked(ip);                     /* (a descriptor's: another thread may close it) */
    const char *p = path;
    /* openat2's flags, checked in this walk, the open's own: a check made
       in a walk of its own before could be raced (a link swapped in, a
       directory renamed away, while a lookup slept: the second audit) */
    uint32_t rf = current ? current->walk_resolve : 0;
    struct mount *start_mnt = ip.mnt;
    int slash = 0;                      /* the path's last name had a '/' after it: a directory */
    for (;;) {
        if ((rf & WALK_NO_XDEV) && ip.mnt != start_mnt)
            return -EXDEV;
        while (*p == '/')
            p++;
        if (!*p && lw->depth > 0) {     /* a link's text done: on with what followed it */
            kfree(lw->text);
            lw->depth--;
            lw->text = lw->saved[lw->depth].text;
            p = lw->saved[lw->depth].rest;
            continue;
        }
        if (!*p) {
            if (want_parent)
                return -EISDIR;         /* "/" or "dir/" has no last name */
            if (slash && (ip.ip->mode & S_IFMT) != S_IFDIR)
                return -ENOTDIR;        /* ("file/": as Linux) */
            *out = ip;
            return 0;
        }
        const char *name = p;
        while (*p && *p != '/')
            p++;
        size_t len = (size_t)(p - name);
        if (len > NAME_MAX)
            return -ENAMETOOLONG;
        const char *rest = p;
        while (*rest == '/')
            rest++;
        int final = !*rest && lw->depth == 0 && !lw->text;     /* the path's last name */
        if (final && *p == '/')
            slash = 1;
        if ((ip.ip->mode & S_IFMT) != S_IFDIR)
            return -ENOTDIR;
        int sr = may(ip.ip, 1);         /* search permission on each directory */
        if (sr < 0)
            return sr;
        if (ip.ip->autofs && !dotname(name, len)) {    /* into an automount: the daemon mounts it first */
            int ar = autofs_trigger(ip.ip);
            if (ar < 0)
                return ar;
            struct path np = mount_down(ip);
            if (np.ip != ip.ip) {       /* (mounted over: this name again, in what is there now) */
                ip = np;
                p = name;
                continue;
            }
        }
        if (want_parent && final) {
            *out = ip;
            *last = name;
            *last_len = len;
            return 0;
        }
        if (len == 1 && name[0] == '.')
            continue;
        if (len == 2 && name[0] == '.' && name[1] == '.') {
            if (same(ip, proot))
                continue;               /* no way up out of the root */
            while (mount_up(&ip))       /* up out of a mounted filesystem */
                if (same(ip, proot))
                    break;
            if (same(ip, proot) || !ip.ip->parent || mount_is_top(ip))
                continue;               /* (the top of a tree not mounted anywhere) */
            ip.ip = ip.ip->parent;
            ip = mount_down(ip);
            if ((rf & (WALK_BENEATH | WALK_IN_ROOT)) && !under(ip, proot))
                return -EXDEV;          /* (moved out from under the root meanwhile) */
            continue;
        }
        struct inode *next;
        if (ip.ip->dyn_lookup) {
            int r = ip.ip->dyn_lookup(ip.ip, name, len, &next);
            if (r < 0)
                return r;
        } else {
            char vbuf[16];
            size_t vlen = len;          /* (/proc in a pid namespace: by its numbers) */
            const char *vname = procfs_lookup_name(ip.ip, name, &vlen, vbuf, sizeof vbuf);
            struct dentry *d = dir_find(ip.ip, vname, vlen);
            if (!d)
                return -ENOENT;
            next = d->inode;
        }
        if ((next->mode & S_IFMT) == S_IFLNK && (!final || !want_parent)) {
            /* follow: resolve the target relative to the directory holding it */
            if (++lw->count > MAXSYMLINKS || (mount_flags(ip.mnt) & MNT_NOSYMFOLLOW))
                return -ELOOP;          /* (nosymfollow: none followed on that mount) */
            int r = may_follow_link(ip.ip, next);
            if (r < 0)
                return r;
            if ((rf & WALK_NO_SYMLINKS) || ((rf & WALK_NO_MAGICLINKS) && magic_link(next)))
                return -ELOOP;
            struct path to;
            int mr = next->magic ? next->magic(next, &to) : MAGIC_TEXT;
            if (mr < 0)
                return mr;
            if (mr != MAGIC_TEXT) {
                ip = to;                /* (the place itself: a symlink there is not followed on) */
                continue;
            }
            char *text = 0;
            if ((r = link_text(next, &text)) < 0)
                return r;
            if (*rest) {                /* more after it: kept */
                if (lw->depth >= LINK_NEST) {
                    kfree(text);
                    return -ELOOP;
                }
                lw->saved[lw->depth].text = lw->text;
                lw->saved[lw->depth].rest = rest;
                lw->depth++;
            } else {
                kfree(lw->text);        /* (it ended with this link) */
            }
            lw->text = text;
            p = text;
            if (*p == '/') {
                ip = proot;
                if (!ip.mnt)
                    ip.mnt = mount_find(ip.ip);
            }
            continue;
        }
        ip.ip = next;
        ip = mount_down(ip);
    }
}

static int walk(struct path cwd, const char *path, int want_parent, struct path *out,
                const char **last, size_t *last_len)
{
    struct linkwalk lw;
    lw.count = lw.depth = 0;
    lw.text = 0;
    int r = walk_links(cwd, path, want_parent, &lw, out, last, last_len);
    if (r == 0)
        walked(*out);
    linkwalk_end(&lw);
    return r;
}

/* the directory a path's last name is in; *mnt the mount it is seen through */
/* "." or "..": a path's last part that names no entry of its own */
static int dotname(const char *name, size_t len)
{
    return (len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.');
}

static int walk_parent(struct path cwd, const char *path, struct inode **dir, const char **last,
                       size_t *last_len, struct mount **mnt)
{
    struct path d;
    int r = walk(cwd, path, 1, &d, last, last_len);
    if (r == 0) {
        *dir = d.ip;
        if (mnt)
            *mnt = d.mnt ? d.mnt : mount_find(d.ip);
    }
    return r;
}

/* a change in a directory seen through m: -EROFS on a read-only mount.
   Not the kernel's own (cred_kernel: /sys and /dev entries for a device a
   confined server registers): its mounts are the caller's namespace's,
   where sysfs may not be at all, only a read-only root (lib/confine.c) */
static int writable(struct mount *m)
{
    if (cred_is_kernel())
        return 0;
    return mount_flags(m) & MNT_RDONLY ? -EROFS : 0;
}

int fs_lookup_path(struct path cwd, const char *path, struct path *out)
{
    int r = walk(cwd, path, 0, out, 0, 0);
    if (r == 0 && !out->mnt)
        out->mnt = mount_find(out->ip);
    return r;
}

int fs_lookup(struct path cwd, const char *path, struct inode **out)
{
    struct path p;
    int r = walk(cwd, path, 0, &p, 0, 0);
    if (r == 0)
        *out = p.ip;
    return r;
}

/* a new file belongs to its creator (on disk: written back) */
static void owned(struct inode *dir, struct inode *ip, const char *name, size_t len)
{
    uint32_t mode = ip->mode, uid = ip->uid, gid = ip->gid;
    cred_new_inode(dir, ip);
    acl_inherit(dir, ip);
    /* written back when that changed it (a FUSE server made it its
       caller's already: a setattr more would move its ctime) */
    if (ip->ops && ip->ops->changed && (ip->mode != mode || ip->uid != uid || ip->gid != gid))
        ip->ops->changed(ip);
    fsn_child(dir, FSN_CREATE, name, len, ip, 0);
}

/* name in dir is gone: the directory hears, and the inode if that was its
   last name (or something else's, if not: its link count changed) */
static void removed(struct inode *dir, const char *name, size_t len, struct inode *victim)
{
    int isdir = (victim->mode & S_IFMT) == S_IFDIR;
    if (!isdir)
        fsn_self(victim, FSN_ATTRIB);   /* its link count, then perhaps itself */
    if (victim->nlink == 0 || isdir)
        fsn_self(victim, FSN_DELETE_SELF);
    fsn_child(dir, FSN_DELETE, name, len, victim, 0);
}

/* the directory path's last name is in (O_CREAT's sticky check) */
int fs_lookup_parent(struct path cwd, const char *path, struct inode **dir)
{
    const char *name;
    size_t len;
    struct mount *m;
    return walk_parent(cwd, path, dir, &name, &len, &m);
}

int fs_create(struct path cwd, const char *path, uint32_t mode, struct inode **out)
{
    struct inode *dir;
    struct mount *m;
    const char *name;
    size_t len;
    int r = walk_parent(cwd, path, &dir, &name, &len, &m);
    if (r < 0)
        return r;
    if ((len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.'))
        return -EEXIST;
    struct inode *found;
    if (dir_lookup(dir, name, len, &found) == 0) {
        *out = found;
        return -EEXIST;
    }
    if ((r = writable(m)) < 0 || (r = may(dir, 3)) < 0)
        return r;
    mode = acl_new_mode(dir, mode);
    if (dir->ops) {
        r = dir->ops->create(dir, name, len, mode, 0, 0, out);
        if (r == 0) {
            (*out)->pins++;             /* (its name may go again at once: open looks at nlink) */
            owned(dir, *out, name, len);
            (*out)->pins--;
        }
        return r;
    }
    if (dir->dyn_lookup || procfs_locked(dir))
        return -EACCES;                 /* /proc: the kernel's alone */
    if (dir->cg && (mode & S_IFMT) != S_IFDIR)
        return -EPERM;                  /* a cgroup holds cgroups and its own files */
    struct inode *ip = inode_new(mode, dir->dev);
    if (!ip)
        return -ENOMEM;
    r = dir_add(dir, name, len, ip);
    if (r < 0) {
        kfree(ip);
        return r;
    }
    owned(dir, ip, name, len);
    if (dir->cg && (r = cgroup_mkdir(dir, ip)) < 0) {
        struct dentry **link = dir_slot(dir, name, len);
        struct dentry *d = *link;
        *link = d->next;
        kfree(d->name);
        kfree(d);
        fs_inode_free(ip);
        return r;
    }
    if ((mode & S_IFMT) == S_IFDIR)
        dir->nlink++;                   /* (its "..": rmdir takes it back) */
    *out = ip;
    return 0;
}

int fs_symlink(struct path cwd, const char *path, const char *target)
{
    struct inode *ip, *dir;
    struct mount *m;
    const char *name;
    size_t len;
    int w = walk_parent(cwd, path, &dir, &name, &len, &m);
    if (w < 0)
        return w;
    if (dir->ops) {
        if (dir_lookup(dir, name, len, &ip) == 0)
            return -EEXIST;
        int pr = writable(m);
        if (pr < 0 || (pr = may(dir, 3)) < 0)
            return pr;
        pr = dir->ops->create(dir, name, len, S_IFLNK | 0777, 0, target, &ip);
        if (pr == 0)
            owned(dir, ip, name, len);
        return pr;
    }
    char *text = kstrdup(target);       /* (first: no link without its text) */
    if (!text)
        return -ENOMEM;
    int r = fs_create(cwd, path, S_IFLNK | 0777, &ip);
    if (r < 0) {
        kfree(text);
        return r;
    }
    ip->link = text;
    ip->size = strlen(target);
    return 0;
}

int fs_unlink(struct path cwd, const char *path)
{
    struct inode *dir;
    struct mount *m;
    const char *name;
    size_t len;
    int r = walk_parent(cwd, path, &dir, &name, &len, &m);
    if (r < 0 || (r = writable(m)) < 0)
        return r;
    struct inode *victim;
    if ((r = dir_lookup(dir, name, len, &victim)) < 0)
        return r;
    if ((r = may_delete(dir, victim)) < 0)
        return r;
    if (procfs_locked(dir))
        return -EPERM;
    if (mount_covers(victim))
        return -EBUSY;                  /* (podman unlinks its namespace's file and counts on this) */
    if (dir->ops) {
        if ((victim->mode & S_IFMT) == S_IFDIR)
            return -EISDIR;
        victim->pins++;                 /* (another may remove it while this waits) */
        r = dir->ops->unlink(dir, name, len, 0);
        if (r == 0)
            removed(dir, name, len, victim);
        victim->pins--;
        inode_reclaim(victim);
        return r;
    }
    struct dentry **link = &dir->children;
    for (; *link; link = &(*link)->next) {
        struct dentry *d = *link;
        if (strlen(d->name) != len || memcmp(d->name, name, len) != 0)
            continue;
        if ((d->inode->mode & S_IFMT) == S_IFDIR)
            return -EISDIR;
        *link = d->next;
        if (--d->inode->nlink == 0 && !d->inode->opens) {
            fs_truncate(d->inode, 0);   /* else at the last close */
            if (d->inode->gone)
                d->inode->gone(d->inode);
        }
        struct inode *ip = d->inode;
        removed(dir, name, len, ip);
        if (ip->nlink == 0 && ip->opens && !ip->dname)
            ip->dname = d->name;        /* (still open: "/dir/name (deleted)" in /proc) */
        else
            kfree(d->name);
        kfree(d);
        inode_reclaim(ip);
        return 0;
    }
    return -ENOENT;
}

/* a generated file's whole text (ticket 0151): into a buffer as big as it
   needs, from 32 KiB, doubled while the text does not fit (a generator
   returns the length it would have written, as snprintf), up to GEN_CAP;
   *out the kmalloc'd text (the caller frees it), its length the result */
#define GEN_FIRST (32u << 10)
#define GEN_CAP   (16u << 20)

long fs_gen(struct inode *ip, char **out)
{
    *out = 0;
    for (size_t size = GEN_FIRST;; size *= 2) {
        char *g = kmalloc(size);
        if (!g)
            return -ENOMEM;
        long len = ip->gen(ip, g, size);
        if (len < 0) {                  /* (a generator may fail: its error) */
            kfree(g);
            return len;
        }
        if ((size_t)len < size - 1 || size >= GEN_CAP) {
            if ((size_t)len > size - 1)
                len = (long)(size - 1);
            *out = g;
            return len;
        }
        kfree(g);
    }
}

long fs_read(struct inode *ip, uint64_t off, void *buf, uint64_t n)
{
    if (ip->ops)
        return ip->ops->read(ip, off, buf, n);
    if (ip->rw)
        return ip->rw(ip, off, buf, n, 0);
    if (ip->gen) {                      /* (by an open file: syscall.c's, one text per open) */
        char *g;
        long len = fs_gen(ip, &g);
        if (len < 0)
            return len;
        long r = 0;
        if ((uint64_t)len > off) {
            r = (long)((uint64_t)len - off < n ? (uint64_t)len - off : n);
            memcpy(buf, g + off, (size_t)r);
        }
        kfree(g);
        return r;
    }
    if (off >= ip->size)
        return 0;
    if (n > ip->size - off)
        n = ip->size - off;
    char *dst = buf;
    uint64_t done = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint64_t page = pos / PAGE_SIZE, in = pos % PAGE_SIZE;
        uint64_t chunk = PAGE_SIZE - in;
        if (chunk > n - done)
            chunk = n - done;
        if (page < ip->npages && ip->pages[page])
            memcpy(dst + done, (char *)P2V(ip->pages[page]) + in, chunk);
        else
            memset(dst + done, 0, chunk);   /* a hole */
        done += chunk;
    }
    return (long)n;
}

/* the pages RAM files hold, counted as they get and lose them; the file
   counts its own too: pages put in an inode by others (a driver's buffer,
   another process's memory) are not counted, and not taken off */
uint64_t fs_shmem;

static void shmem_page(struct inode *ip)
{
    fs_shmem++;
    ip->nshmem++;
}

static void shmem_gone(struct inode *ip)
{
    if (ip->nshmem) {
        fs_shmem--;
        ip->nshmem--;
    }
}

/* a file whose pages are read-only memory (fs_rom_pages) gets RAM copies
   of them before its first change; -ENOMEM: none (the pages copied so far
   stay copied) */
static int unrom(struct inode *ip)
{
    if (!ip->rom)
        return 0;
    for (uint64_t i = 0; i < ip->npages; i++) {
        uint64_t old = ip->pages[i];
        if (!old || frame_is_ram(old))
            continue;
        uint64_t f = frame_alloc_at(i * PAGE_SIZE);
        if (!f)
            return -ENOMEM;
        uint64_t end = (i + 1) * PAGE_SIZE <= ip->size ? PAGE_SIZE :
                       ip->size > i * PAGE_SIZE ? ip->size - i * PAGE_SIZE : 0;
        memcpy(P2V(f), P2V(old), end);  /* (past the end: the next file's bytes; zeros here) */
        ip->pages[i] = f;
        shmem_page(ip);
    }
    ip->rom = 0;
    return 0;
}

/* the file's contents are the memory at pa (page-aligned, read-only,
   lasting as long as the kernel: an initramfs left in flash); its pages
   until something changes it */
int fs_rom_pages(struct inode *ip, uint64_t pa, uint64_t size)
{
    uint64_t n = PAGE_ROUND_UP(size) / PAGE_SIZE;
    if ((pa & (PAGE_SIZE - 1)) || ip->ops || ip->npages || fs_ensure_pages(ip, n) < 0)
        return -EINVAL;
    for (uint64_t i = 0; i < n; i++)
        ip->pages[i] = pa + i * PAGE_SIZE;
    ip->size = size;
    ip->rom = 1;
    return 0;
}

/* an empty file's contents: the whole pages at data (a boot module's,
   page-aligned) taken as its own, not copied (the initramfs's firmware
   alone is ~100 MB: it was there twice until the module went); the last,
   partial page copied, so nothing past the end shows (the next entry's
   header lies there). -1: not so taken (the caller copies) */
int fs_adopt_pages(struct inode *ip, const void *data, uint64_t size)
{
    uint64_t pa = V2P((void *)data), whole = size / PAGE_SIZE, n = PAGE_ROUND_UP(size) / PAGE_SIZE;
    if ((pa & (PAGE_SIZE - 1)) || !same_colour(pa, 0) || !whole || ip->ops || ip->npages || ip->rom || fs_ensure_pages(ip, n) < 0)
        return -1;
    uint64_t i = 0;
    for (; i < whole; i++) {
        if (frame_adopt(pa + i * PAGE_SIZE) < 0)
            break;
        ip->pages[i] = pa + i * PAGE_SIZE;
        shmem_page(ip);
    }
    for (; i < n; i++) {                /* (the tail; or the rest, if a page was not the module's) */
        uint64_t f = frame_alloc_at(i * PAGE_SIZE);
        if (!f)
            return -ENOMEM;             /* (the pages had so far stay the file's, freed with it) */
        uint64_t k = size - i * PAGE_SIZE < PAGE_SIZE ? size - i * PAGE_SIZE : PAGE_SIZE;
        memcpy(P2V(f), (const char *)data + i * PAGE_SIZE, k);
        ip->pages[i] = f;
        shmem_page(ip);
    }
    ip->size = size;
    return 0;
}

int fs_ensure_pages(struct inode *ip, uint64_t npages)
{
    if (npages > ip->cap) {
        uint64_t cap = ip->cap ? ip->cap : 4;
        while (cap < npages)
            cap *= 2;
        uint64_t *pages = krealloc(ip->pages, cap * sizeof *pages);
        if (!pages)
            return -ENOMEM;
        memset(pages + ip->cap, 0, (cap - ip->cap) * sizeof *pages);
        ip->pages = pages;
        ip->cap = cap;
    }
    if (npages > ip->npages)
        ip->npages = npages;
    return 0;
}

int fs_page(struct inode *ip, uint64_t index, uint64_t *pa, int create)
{
    if (ip->ops)
        return ip->ops->getpage ? ip->ops->getpage(ip, index, pa) : -EINVAL;
    if (create && unrom(ip) < 0)
        return -ENOMEM;
    *pa = index < ip->npages ? ip->pages[index] : 0;
    if (*pa || !create || index * PAGE_SIZE >= ip->size)
        return 0;
    if (current)
        memcg_forget(current);
    uint64_t f;
    if (fs_ensure_pages(ip, index + 1) < 0 || !(f = frame_alloc_at(index * PAGE_SIZE)))
        return -ENOMEM;
    if (memcg_charge(current, f, 1, MEMCG_SHMEM, MEMCG_WAIT) < 0) {
        frame_free(f);
        return -ENOMEM;
    }
    *pa = ip->pages[index] = f;
    shmem_page(ip);
    return 0;
}

/* page index of ip written through a shared mapping: bdflush writes it
   (only a file with a disk behind it, one that has writepage) */
/* the files with such pages, each held (unmapped since, maybe: a process
   gone, a region cut short; bdflush finds them all the same) */
#define MDIRTY_FILES 256
static struct inode *mdirty_files[MDIRTY_FILES];
static int mdirty_nfiles;

int fs_page_mdirty(const struct inode *ip, uint64_t index)
{
    return ip->mdirty_all || (index / 8 < ip->mdirty_n && (ip->mdirty[index / 8] & (1 << (index % 8))));
}

int fs_mdirty_files(void)
{
    return mdirty_nfiles;
}

struct inode *fs_mdirty_take(void)
{
    if (!mdirty_nfiles)
        return 0;
    struct inode *ip = mdirty_files[0];         /* (the oldest first: one written again goes behind) */
    memmove(mdirty_files, mdirty_files + 1, (size_t)--mdirty_nfiles * sizeof mdirty_files[0]);
    return ip;
}

/* the inode under ip that has its pages (an overlay's upper file; that may
   be an overlay's too), or 0: ip has them itself */
struct inode *fs_backing(struct inode *ip)
{
    return ip->ops && ip->ops->backing ? ip->ops->backing(ip) : 0;
}

void fs_page_dirtied(struct inode *ip, uint64_t index)
{
    for (struct inode *b; (b = fs_backing(ip));)
        ip = b;
    if (!ip->ops || !ip->ops->writepage)
        return;
    if (!ip->mdirty_any) {              /* (first since the last time: on the list, held) */
        if (mdirty_nfiles >= MDIRTY_FILES) {
            fs_writeback(ip);           /* (a full list: written now, the old way) */
            return;
        }
        inode_hold(ip);
        mdirty_files[mdirty_nfiles++] = ip;
        ip->mdirty_any = 1;
    }
    uint64_t need = index / 8 + 1;
    if (need > ip->mdirty_n) {
        uint64_t n = need * 2 < 64 ? 64 : need * 2;
        uint8_t *m = krealloc(ip->mdirty, n);
        if (!m) {
            ip->mdirty_all = 1;
            return;
        }
        memset(m + ip->mdirty_n, 0, n - ip->mdirty_n);
        ip->mdirty = m;
        ip->mdirty_n = n;
    }
    ip->mdirty[index / 8] |= (uint8_t)(1 << (index % 8));
}

int fs_writepage(struct inode *ip, uint64_t index)
{
    return ip->ops && ip->ops->writepage ? ip->ops->writepage(ip, index) : 0;
}

int fs_writeback(struct inode *ip)
{
    return ip->ops && ip->ops->writeback ? ip->ops->writeback(ip) : 0;
}

/* the pages a write of n bytes at off would have to make */
static uint64_t missing(struct inode *ip, uint64_t off, uint64_t n)
{
    uint64_t k = 0;
    for (uint64_t i = off / PAGE_SIZE; i <= (off + n - 1) / PAGE_SIZE; i++)
        k += i >= ip->npages || !ip->pages[i];
    return k;
}

long fs_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n)
{
    if (ip->ops)
        return ip->ops->write(ip, off, buf, n);
    if (ip->rw)
        return ip->rw(ip, off, (void *)buf, n, 1);
    if (ip->gen && !(ip->mode & 0222))
        return -EIO;                    /* (a read-only /proc file, root's open: Linux's EIO) */
    if (ip->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))
        return -EPERM;
    if (off > (uint64_t)INT64_MAX || n > (uint64_t)INT64_MAX - off)
        return -EFBIG;                  /* (off + n never wraps: the page array is indexed by it; 0163) */
    if (n && memcg_room(missing(ip, off, n)) < 0)
        return -ENOMEM;                 /* (it may have waited: what follows looks at the file afresh) */
    if (ip->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))
        return -EPERM;
    if ((ip->seals & F_SEAL_GROW) && off + n > ip->size)
        return -EPERM;
    if (n == 0)
        return 0;
    if (unrom(ip) < 0 || fs_ensure_pages(ip, PAGE_ROUND_UP(off + n) / PAGE_SIZE) < 0)
        return -ENOMEM;
    const char *src = buf;
    uint64_t done = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint64_t page = pos / PAGE_SIZE, in = pos % PAGE_SIZE;
        uint64_t chunk = PAGE_SIZE - in;
        if (chunk > n - done)
            chunk = n - done;
        if (!ip->pages[page]) {
            ip->pages[page] = frame_alloc_at(page * PAGE_SIZE);
            if (!ip->pages[page])
                return done ? (long)done : -ENOMEM;
            memcg_charge(current, ip->pages[page], 1, MEMCG_SHMEM, MEMCG_FORCE);
            shmem_page(ip);
        }
        memcpy((char *)P2V(ip->pages[page]) + in, src + done, chunk);
        done += chunk;
    }
    if (off + n > ip->size)
        ip->size = off + n;
    return (long)n;
}

/* the pages from keep on let go: RAM ones freed (a pinned file's, another
   process's memory: unpinned), read-only memory's left */
static void drop_pages(struct inode *ip, uint64_t keep)
{
    for (uint64_t i = keep; i < ip->npages; i++) {
        uint64_t pa = ip->pages[i];
        if (pa && frame_is_ram(pa)) {
            if (ip->pinned)
                frame_unpin(pa);
            else
                frame_free(pa);
            shmem_gone(ip);
        }
        ip->pages[i] = 0;
    }
    if (keep < ip->npages)
        ip->npages = keep;
}

static int truncate_to(struct inode *ip, uint64_t size);

/* (a shrink takes the cut pages out of every mapping: uvm_file_shrunk) */
int fs_truncate(struct inode *ip, uint64_t size)
{
    uint64_t was = ip->size;
    int r = truncate_to(ip, size);
    if (r == 0 && size < was)
        uvm_file_shrunk(ip, size);
    return r;
}

static int truncate_to(struct inode *ip, uint64_t size)
{
    if (ip->ops)
        return ip->ops->truncate(ip, size);
    if (((ip->seals & F_SEAL_SHRINK) && size < ip->size) || ((ip->seals & F_SEAL_GROW) && size > ip->size))
        return -EPERM;
    if (ip->pinned && size != ip->size)
        return -EPERM;                  /* (its size is the memory it was made of) */
    if (unrom(ip) < 0)
        return -ENOMEM;
    uint64_t keep = PAGE_ROUND_UP(size) / PAGE_SIZE;
    drop_pages(ip, keep);
    /* zero the tail of the last kept page, so a later extension reads zeros */
    if (size % PAGE_SIZE && keep && keep <= ip->npages && ip->pages[keep - 1])
        memset((char *)P2V(ip->pages[keep - 1]) + size % PAGE_SIZE, 0,
               PAGE_SIZE - size % PAGE_SIZE);
    ip->size = size;
    return 0;
}

/* fallocate's FALLOC_FL_PUNCH_HOLE: whole pages go (a hole reads as
   zeros), the parts of others are zeroed. A RAM file has no ZERO_RANGE,
   as tmpfs has none. */
int fs_punch(struct inode *ip, uint64_t off, uint64_t len, int zero_range)
{
    if (ip->ops)
        return ip->ops->punch ? ip->ops->punch(ip, off, len, zero_range) : -EOPNOTSUPP;
    if (zero_range)
        return -EOPNOTSUPP;
    if (ip->pinned)
        return -EPERM;                  /* (another process's memory: not this file's to free) */
    if (off >= ip->size)
        return 0;
    if (unrom(ip) < 0)
        return -ENOMEM;
    int to_eof = len >= ip->size - off;  /* (the rest of the last page then holds nothing: it goes too) */
    uint64_t end = to_eof ? ip->size : off + len;
    for (uint64_t pg = off / PAGE_SIZE; pg * PAGE_SIZE < end && pg < ip->npages; pg++) {
        if (!ip->pages[pg])
            continue;
        uint64_t lo = pg * PAGE_SIZE < off ? off - pg * PAGE_SIZE : 0;
        uint64_t hi = (pg + 1) * PAGE_SIZE > end && !to_eof ? end - pg * PAGE_SIZE : PAGE_SIZE;
        if (lo == 0 && hi == PAGE_SIZE) {
            frame_free(ip->pages[pg]);  /* (a program mapping it keeps its own) */
            ip->pages[pg] = 0;
            shmem_gone(ip);
        } else {
            memset((char *)P2V(ip->pages[pg]) + lo, 0, hi - lo);
        }
    }
    return 0;
}

uint64_t fs_resident(struct inode *ip)
{
    uint64_t n = 0;
    for (uint64_t i = 0; i < ip->npages; i++)
        n += ip->pages[i] != 0;
    return n;
}

/* a directory with no name left, seen by who is still in it (a FUSE
   server may say 0 links of any). Not the root of a mount: a bind of it
   is named by where it is mounted */
int fs_removed(struct path p)
{
    return !p.ip->nlink && (p.ip->mode & S_IFMT) == S_IFDIR && !fuse_inode(p.ip) &&
           !(p.mnt && mount_root_inode(p.mnt) == p.ip);
}

/* dir's absolute path, written from the end of buf back to its start:
   the length with the 0, or -ERANGE (buf then holds ""). No depth limit
   but the buffer's. */
int fs_path(struct path dir, char *buf, size_t n)
{
    if (n == 0)
        return -ERANGE;
    buf[0] = 0;
    struct path proot = fs_root_path(), p = dir;
    if (!p.mnt)
        p.mnt = mount_find(p.ip);
    size_t pos = n - 1;
    buf[pos] = 0;
    if (fs_removed(p) && n > 11)        /* (as Linux's d_path) */
        memcpy(buf + (pos -= 10), " (deleted)", 10);
    int named = 0;
    for (int guard = 0; !same(p, proot); guard++) {
        if (guard > 65536)
            goto range;                 /* (a loop: never) */
        if (mount_up(&p))
            continue;                   /* a mounted root is named by its mount point */
        struct inode *ip = p.ip, *parent = ip->parent;
        if (!parent || parent == ip || mount_is_top(p))
            break;
        const char *name = ip->dname ? ip->dname : "?";
        for (struct dentry *d = parent->children; d; d = d->next)
            if (d->inode == ip)
                name = d->name;
        size_t len = strlen(name);
        if (len + 1 > pos)
            goto range;
        pos -= len;
        memcpy(buf + pos, name, len);
        buf[--pos] = '/';
        named = 1;
        p.ip = parent;
    }
    if (!named) {                       /* the root */
        if (n < 2)
            goto range;
        buf[--pos] = '/';
    }
    memmove(buf, buf + pos, n - pos);
    return (int)(n - pos);
range:
    buf[0] = 0;
    return -ERANGE;
}

/* ip's path in its own filesystem, from that filesystem's root (mountinfo's
   root field) */
int fs_inner_path(struct inode *ip, char *buf, size_t n)
{
    const char *names[64];
    int depth = 0;
    for (;;) {
        struct inode *parent = (ip->mode & S_IFMT) == S_IFDIR ? ip->parent : ip->dparent;
        if (depth >= 64 || !parent || parent == ip)
            break;
        const char *name = ip->dname ? ip->dname : "?";
        for (struct dentry *d = parent->children; d; d = d->next)
            if (d->inode == ip)
                name = d->name;
        names[depth++] = name;
        ip = parent;
    }
    if (n < 2)
        return -ERANGE;
    size_t pos = 0;
    buf[0] = '/';
    buf[1] = 0;
    for (int i = depth - 1; i >= 0; i--) {
        size_t len = strlen(names[i]);
        if (pos + 1 + len + 1 > n)
            return -ERANGE;
        buf[pos++] = '/';
        memcpy(buf + pos, names[i], len);
        pos += len;
        buf[pos] = 0;
    }
    return 0;
}

/* Look a path up without following a symlink in its last component. */
int fs_lookup_nofollow(struct path cwd, const char *path, struct inode **out)
{
    struct path p;
    int r = fs_lookup_path_nofollow(cwd, path, &p);
    if (r == 0)
        *out = p.ip;
    return r;
}

/* the same, as a path */
int fs_lookup_path_nofollow(struct path cwd, const char *path, struct path *out)
{
    struct path dir;
    const char *name;
    size_t len = strlen(path);
    if (len && path[len - 1] == '/')
        return fs_lookup_path(cwd, path, out);  /* "link/": what it names, a directory (as Linux) */
    int r = walk(cwd, path, 1, &dir, &name, &len);
    if (r == -EISDIR || (r == 0 && ((len == 1 && name[0] == '.') ||
                                    (len == 2 && name[0] == '.' && name[1] == '.'))))
        return fs_lookup_path(cwd, path, out);
    if (r < 0)
        return r;
    struct inode *ip;
    if ((r = dir_lookup(dir.ip, name, len, &ip)) < 0)
        return r;
    if (!dir.mnt)
        dir.mnt = mount_find(dir.ip);
    *out = mount_down((struct path){ dir.mnt, ip });
    if (current && (current->walk_resolve & WALK_NO_XDEV) && out->mnt != dir.mnt)
        return -EXDEV;                  /* (openat2, O_PATH|O_NOFOLLOW: how podman asks whether it is a mount) */
    return 0;
}

int fs_name(struct mount *m, struct inode *ip, char *buf, size_t n)
{
    if ((ip->mode & S_IFMT) == S_IFDIR) {
        int r = fs_path((struct path){ m, ip }, buf, n);    /* (its length: 0 here, as below) */
        return r < 0 ? r : 0;
    }
    struct path at = { m, ip };
    if (m && mount_up(&at))             /* a file mounted on a file: named by where it is mounted */
        return fs_name(at.mnt, at.ip, buf, n);
    struct inode *dir = ip->dparent;
    if (!dir && !ip->ops && ip->dname) {        /* a memfd: "/memfd:NAME (deleted)" */
        size_t k = strlen(ip->dname);
        if (k + 12 > n)
            return -ERANGE;
        buf[0] = '/';
        memcpy(buf + 1, ip->dname, k);
        memcpy(buf + 1 + k, " (deleted)", 11);
        return 0;
    }
    if (!dir)
        return -ENOENT;
    const char *name = dir->ops || ip->nlink == 0 ? ip->dname : 0;
    if (ip->nlink)
        for (struct dentry *d = dir->children; d; d = d->next)
            if (d->inode == ip)
                name = d->name;
    if (!name)
        return -ENOENT;                 /* unlinked, its name not kept */
    int r = fs_path((struct path){ m, dir }, buf, n);
    if (r < 0)
        return r;
    const char *gone = ip->nlink == 0 ? " (deleted)" : "";     /* (unlinked, still open: as Linux) */
    size_t len = strlen(buf), nl = strlen(name), gl = strlen(gone);
    if (len + 1 + nl + gl + 1 > n)
        return -ERANGE;
    if (len > 1)
        buf[len++] = '/';
    memcpy(buf + len, name, nl);
    memcpy(buf + len + nl, gone, gl + 1);
    return 0;
}

static struct dentry **dir_slot(struct inode *dir, const char *name, size_t len)
{
    for (struct dentry **link = &dir->children; *link; link = &(*link)->next)
        if (strlen((*link)->name) == len && memcmp((*link)->name, name, len) == 0)
            return link;
    return 0;
}

int fs_rmdir(struct path cwd, const char *path)
{
    struct inode *dir;
    struct mount *m;
    const char *name;
    size_t len;
    int r = walk_parent(cwd, path, &dir, &name, &len, &m);
    if (r < 0 || (r = writable(m)) < 0)
        return r;
    if (len == 1 && name[0] == '.')
        return -EINVAL;
    if (len == 2 && name[0] == '.' && name[1] == '.')
        return -ENOTEMPTY;
    struct inode *victim;
    if ((r = dir_lookup(dir, name, len, &victim)) < 0)
        return r;
    if ((r = may_delete(dir, victim)) < 0)
        return r;
    if (procfs_locked(dir))
        return -EPERM;
    if (dir->ops) {
        struct inode *ip = victim;
        if ((ip->mode & S_IFMT) != S_IFDIR)
            return -ENOTDIR;
        if (ip->mountpoint)
            return -EBUSY;
        r = dir->ops->unlink(dir, name, len, 1);
        if (r == 0)
            removed(dir, name, len, ip);
        return r;
    }
    struct dentry **link = dir_slot(dir, name, len);
    if (!link)
        return -ENOENT;
    struct dentry *d = *link;
    if ((d->inode->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if (d->inode->cg && (r = cgroup_rmdir(d->inode)) < 0)
        return r;                       /* (its control files gone with it) */
    if (d->inode->children)
        return -ENOTEMPTY;
    if (d->inode->mountpoint)
        return -EBUSY;
    *link = d->next;
    dir->nlink--;
    d->inode->nlink = 0;                /* open descriptors keep the inode */
    struct inode *gone = d->inode;
    removed(dir, name, len, gone);
    if (!gone->dname)
        gone->dname = d->name;          /* (a process still in it: "/dir/name (deleted)") */
    else
        kfree(d->name);
    kfree(d);
    inode_reclaim(gone);
    return 0;
}

/* oldpath from odir, newpath from ndir (each: unless absolute) */
int fs_link(struct path odir, const char *oldpath, struct path ndir, const char *newpath)
{
    struct path old;
    int r = fs_lookup_path_nofollow(odir, oldpath, &old);
    if (r < 0)
        return r;
    return fs_link_path(old, ndir, newpath);
}

/* the file at old linked as newpath (linkat's AT_SYMLINK_FOLLOW and
   AT_EMPTY_PATH find old their own way) */
int fs_link_path(struct path old, struct path ndir, const char *newpath)
{
    struct inode *ip, *dir;
    struct mount *m;
    const char *name;
    size_t len;
    int r;
    ip = old.ip;
    if ((ip->mode & S_IFMT) == S_IFDIR)
        return -EPERM;
    if (ip->nlink == 0 && !ip->tmpfile)
        return -ENOENT;                 /* (unlinked, still open: not brought back, as Linux) */
    r = walk_parent(ndir, newpath, &dir, &name, &len, &m);
    if (r < 0)
        return r;
    struct inode *found;
    if (dotname(name, len) || dir_lookup(dir, name, len, &found) == 0)
        return -EEXIST;                 /* ("." and "..": there, never made) */
    if (dir->sb != ip->sb || dir->dev != ip->dev || (old.mnt && m && old.mnt != m))
        return -EXDEV;                  /* (another mount: even of the same filesystem) */
    if ((r = writable(m)) < 0 || (r = may(dir, 3)) < 0 || (r = may_hardlink(ip)) < 0)
        return r;
    if (procfs_locked(dir))
        return -EPERM;
    if (dir->ops) {
        ip->pins++;
        r = dir->ops->link(dir, name, len, ip);
        ip->pins--;
        if (r < 0)
            inode_reclaim(ip);          /* (removed meanwhile) */
    } else if ((r = dir_add(dir, name, len, ip)) == 0)
        ip->nlink++;
    if (r == 0)
        ip->tmpfile = 0;                /* (named now: as any file after) */
    if (r == 0) {
        fsn_self(ip, FSN_ATTRIB);
        fsn_child(dir, FSN_CREATE, name, len, ip, 0);
    }
    return r;
}

/* directory a is b or above it, mount points crossed */
int fs_is_ancestor(struct inode *a, struct inode *b)
{
    for (int n = 0; n < 4096; n++) {
        if (a == b)
            return 1;
        if (!b->parent || b->parent == b)
            return 0;
        b = b->parent;
    }
    return 0;
}

static int do_rename(struct path obase, const char *oldpath, struct path nbase, const char *newpath);

int fs_rename(struct path obase, const char *oldpath, struct path nbase, const char *newpath)
{
    struct inode *odir, *ndir, *src = 0, *dst = 0;
    const char *oname, *nname;
    size_t olen, nlen;
    /* who is where before, for the events after */
    if (walk_parent(obase, oldpath, &odir, &oname, &olen, 0) < 0 ||
        walk_parent(nbase, newpath, &ndir, &nname, &nlen, 0) < 0 ||
        dir_lookup(odir, oname, olen, &src) < 0)
        return do_rename(obase, oldpath, nbase, newpath);
    if (dir_lookup(ndir, nname, nlen, &dst) < 0)
        dst = 0;
    src->pins++;
    if (dst)
        dst->pins++;
    int r = do_rename(obase, oldpath, nbase, newpath);
    src->pins--;
    if (dst)
        dst->pins--;
    if (r < 0 || src == dst) {
        if (dst && dst != src)
            inode_reclaim(dst);         /* (removed meanwhile) */
        inode_reclaim(src);
        return r;
    }
    uint32_t cookie = fsn_cookie();
    fsn_child(odir, FSN_MOVED_FROM, oname, olen, src, cookie);
    fsn_child(ndir, FSN_MOVED_TO, nname, nlen, src, cookie);
    fsn_self(src, FSN_MOVE_SELF);
    if (dst) {
        if (dst->nlink == 0 || (dst->mode & S_IFMT) == S_IFDIR)
            fsn_self(dst, FSN_DELETE_SELF);
        else
            fsn_self(dst, FSN_ATTRIB);
    }
    fs_named(src, ndir);
    if (src->dname) {                   /* the name it is now found under */
        char *n = kmalloc(nlen + 1);
        if (n) {
            memcpy(n, nname, nlen);
            n[nlen] = 0;
            kfree(src->dname);
            src->dname = n;
        }
    }
    if (dst)
        inode_reclaim(dst);             /* (its last name was this) */
    return r;
}

/* a RAM directory's entry moved, over what was there */
static int ram_rename(struct inode *odir, const char *oname, size_t olen, struct inode *ndir, const char *nname,
                      size_t nlen)
{
    struct dentry **olink = dir_slot(odir, oname, olen);
    if (!olink || !ndir->nlink)
        return -ENOENT;                 /* (or into a removed directory) */
    struct dentry *d = *olink;
    struct inode *ip = d->inode;
    int isdir = (ip->mode & S_IFMT) == S_IFDIR;
    if (isdir && fs_is_ancestor(ip, ndir))
        return -EINVAL;
    char *copy = kmalloc(nlen + 1);     /* (before anything is dropped) */
    if (!copy)
        return -ENOMEM;
    memcpy(copy, nname, nlen);
    copy[nlen] = 0;
    struct dentry **nlink_ = dir_slot(ndir, nname, nlen);
    if (nlink_) {
        struct dentry *t = *nlink_;
        int tdir = (t->inode->mode & S_IFMT) == S_IFDIR;
        if (t == d || (isdir && !tdir) || (!isdir && tdir) || (tdir && t->inode->children)) {
            kfree(copy);
            return t == d ? 0 : isdir && !tdir ? -ENOTDIR : !isdir ? -EISDIR : -ENOTEMPTY;
        }
        /* drop the target */
        *nlink_ = t->next;
        if (tdir) {
            ndir->nlink--;
            t->inode->nlink = 0;
        } else if (--t->inode->nlink == 0 && !t->inode->opens) {
            fs_truncate(t->inode, 0);
            if (t->inode->gone)
                t->inode->gone(t->inode);
        }
        kfree(t->name);
        kfree(t);
        olink = dir_slot(odir, oname, olen);   /* the list may have changed */
        d = *olink;
    }
    /* move the entry: new name, new directory */
    *olink = d->next;
    kfree(d->name);
    d->name = copy;
    d->cookie = dentry_cookie();
    d->next = ndir->children;
    ndir->children = d;
    if (isdir && odir != ndir) {
        odir->nlink--;
        ndir->nlink++;
        ip->parent = ndir;
    }
    return 0;
}

static int do_rename(struct path obase, const char *oldpath, struct path nbase, const char *newpath)
{
    struct inode *odir, *ndir;
    struct mount *om, *nm;
    const char *oname, *nname;
    size_t olen, nlen;
    int r = walk_parent(obase, oldpath, &odir, &oname, &olen, &om);
    if (r < 0)
        return r;
    r = walk_parent(nbase, newpath, &ndir, &nname, &nlen, &nm);
    if (r < 0)
        return r;
    if (dotname(oname, olen) || dotname(nname, nlen))
        return -EBUSY;                  /* (Linux's: "." and ".." are not names to move) */
    if (odir->sb != ndir->sb || odir->dev != ndir->dev || om != nm)
        return -EXDEV;
    if ((r = writable(om)) < 0)
        return r;
    {
        struct inode *src, *dst;
        if ((r = dir_lookup(odir, oname, olen, &src)) < 0)
            return r;
        if ((r = may_delete(odir, src)) < 0)
            return r;
        if (dir_lookup(ndir, nname, nlen, &dst) == 0)
            r = dst == src ? 0 : may_delete(ndir, dst);
        else
            r = may(ndir, 3);
        if (r < 0)
            return r;
        /* a directory moving to another parent rewrites its ".." */
        if ((src->mode & S_IFMT) == S_IFDIR && odir != ndir && (r = may(src, 2)) < 0)
            return r;
        if (procfs_locked(odir))
            return -EPERM;
    }
    if (odir->ops) {
        struct inode *ip, *t;
        if ((r = dir_lookup(odir, oname, olen, &ip)) < 0)
            return r;
        if ((ip->mode & S_IFMT) == S_IFDIR && fs_is_ancestor(ip, ndir))
            return -EINVAL;
        if (dir_lookup(ndir, nname, nlen, &t) == 0 && t->mountpoint)
            return -EBUSY;
        return odir->ops->rename(odir, oname, olen, ndir, nname, nlen);
    }
    return ram_rename(odir, oname, olen, ndir, nname, nlen);
}

/* renameat2's RENAME_EXCHANGE: the two names swap what they name, at once.
   Both must be there; a directory may not go below itself; the in-memory
   filesystem's only (a disk's: EINVAL, as Linux's without support) */
int fs_exchange(struct path obase, const char *oldpath, struct path nbase, const char *newpath)
{
    struct inode *odir, *ndir;
    struct mount *om, *nm;
    const char *oname, *nname;
    size_t olen, nlen;
    int r = walk_parent(obase, oldpath, &odir, &oname, &olen, &om);
    if (r < 0 || (r = walk_parent(nbase, newpath, &ndir, &nname, &nlen, &nm)) < 0)
        return r;
    if (dotname(oname, olen) || dotname(nname, nlen))
        return -EBUSY;
    if (odir->sb != ndir->sb || odir->dev != ndir->dev || om != nm)
        return -EXDEV;
    if ((r = writable(om)) < 0)
        return r;
    struct inode *a, *b;
    if ((r = dir_lookup(odir, oname, olen, &a)) < 0 || (r = dir_lookup(ndir, nname, nlen, &b)) < 0)
        return r;
    if ((r = may_delete(odir, a)) < 0 || (r = may_delete(ndir, b)) < 0)
        return r;
    int adir = (a->mode & S_IFMT) == S_IFDIR, bdir = (b->mode & S_IFMT) == S_IFDIR;
    if (odir != ndir && ((adir && (r = may(a, 2)) < 0) || (bdir && (r = may(b, 2)) < 0)))
        return r;                       /* (a directory moving rewrites its "..") */
    if (procfs_locked(odir) || procfs_locked(ndir))
        return -EPERM;
    if (odir->ops || ndir->ops)
        return -EINVAL;
    if (a == b)
        return 0;
    if ((adir && fs_is_ancestor(a, ndir)) || (bdir && fs_is_ancestor(b, odir)))
        return -EINVAL;
    if (a->mountpoint || b->mountpoint)
        return -EBUSY;
    struct dentry **al = dir_slot(odir, oname, olen), **bl = dir_slot(ndir, nname, nlen);
    if (!al || !bl)
        return -ENOENT;
    (*al)->inode = b;
    (*bl)->inode = a;
    if (odir != ndir) {
        if (adir) {
            a->parent = ndir;
            odir->nlink--, ndir->nlink++;
        }
        if (bdir) {
            b->parent = odir;
            ndir->nlink--, odir->nlink++;
        }
    }
    struct inode *ap = a->dparent, *bp = b->dparent;
    fs_named(a, bp);
    fs_named(b, ap);
    char *an = a->dname;
    a->dname = b->dname, b->dname = an;
    uint32_t cookie = fsn_cookie();
    fsn_child(odir, FSN_MOVED_FROM, oname, olen, a, cookie);
    fsn_child(ndir, FSN_MOVED_TO, nname, nlen, a, cookie);
    cookie = fsn_cookie();
    fsn_child(ndir, FSN_MOVED_FROM, nname, nlen, b, cookie);
    fsn_child(odir, FSN_MOVED_TO, oname, olen, b, cookie);
    fsn_self(a, FSN_MOVE_SELF);
    fsn_self(b, FSN_MOVE_SELF);
    return 0;
}

/* ---- a layer's entries, by its directory's inode (fs/overlay.c): any
   filesystem's, unchecked and unannounced; the caller saw to who may ---- */

int fs_ll_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    return dir_lookup(dir, name, len, out);
}

int fs_ll_create(struct inode *dir, const char *name, size_t len, uint32_t mode, uint32_t rdev, const char *link,
                 struct inode **out)
{
    if (dir->ops)
        return dir->ops->create(dir, name, len, mode, rdev, link, out);
    if (dir_find(dir, name, len))
        return -EEXIST;
    struct inode *ip = inode_new(mode, dir->dev);
    if (!ip)
        return -ENOMEM;
    ip->rdev = rdev;
    if (link && (!(ip->link = kstrdup(link)) || !(ip->size = strlen(link)))) {
        fs_inode_free(ip);
        return -ENOMEM;
    }
    int r = dir_add(dir, name, len, ip);
    if (r < 0) {
        fs_inode_free(ip);
        return r;
    }
    if ((mode & S_IFMT) == S_IFDIR)
        dir->nlink++;
    fs_stamp(dir, FS_MTIME | FS_CTIME);
    *out = ip;
    return 0;
}

int fs_ll_unlink(struct inode *dir, const char *name, size_t len, int isdir)
{
    struct inode *ip;
    int r = dir_lookup(dir, name, len, &ip);
    if (r < 0)
        return r;
    if (((ip->mode & S_IFMT) == S_IFDIR) != isdir)
        return isdir ? -ENOTDIR : -EISDIR;
    if (ip->mountpoint)
        return -EBUSY;
    if (dir->ops) {
        if ((r = dir->ops->unlink(dir, name, len, isdir)) == 0 && !isdir)
            inode_reclaim(ip);
        return r;
    }
    if (isdir && ip->children)
        return -ENOTEMPTY;
    struct dentry **link = dir_slot(dir, name, len), *d = *link;
    *link = d->next;
    kfree(d->name);
    kfree(d);
    fs_stamp(dir, FS_MTIME | FS_CTIME);
    if (isdir) {
        dir->nlink--;
        ip->nlink = 0;
        inode_reclaim(ip);
        return 0;
    }
    if (--ip->nlink == 0 && !ip->opens)
        fs_truncate(ip, 0);
    inode_reclaim(ip);
    return 0;
}

int fs_ll_link(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    if (dir->ops)
        return dir->ops->link ? dir->ops->link(dir, name, len, ip) : -EPERM;
    int r = dir_add(dir, name, len, ip);
    if (r == 0)
        ip->nlink++;
    return r;
}

int fs_ll_rename(struct inode *odir, const char *oname, size_t olen, struct inode *ndir, const char *nname, size_t nlen)
{
    if (odir->ops)
        return odir->ops->rename(odir, oname, olen, ndir, nname, nlen);
    int r = ram_rename(odir, oname, olen, ndir, nname, nlen);
    struct inode *ip;
    if (r == 0 && dir_lookup(ndir, nname, nlen, &ip) == 0)
        fs_named(ip, ndir);
    return r;
}

/* a RAM directory's entries, the newest first; *pos: the cookie of the last one given (0: none yet) */
int fs_ll_next(struct inode *dir, uint64_t *pos, char *name, size_t n, uint64_t *ino, uint32_t *mode)
{
    for (struct dentry *d = dir->children; d; d = d->next)
        if (!*pos || d->cookie < *pos) {
            ksnprintf(name, n, "%s", d->name);
            *ino = d->inode->ino;
            *mode = d->inode->mode;
            *pos = d->cookie;
            return 1;
        }
    return 0;
}

int fs_mknod(struct path cwd, const char *path, uint32_t mode, uint32_t rdev)
{
    struct inode *ip, *dir;
    struct mount *m;
    const char *name;
    size_t len;
    int w = walk_parent(cwd, path, &dir, &name, &len, &m);
    if (w < 0)
        return w;
    if ((mode & S_IFMT) == S_IFBLK || ((mode & S_IFMT) == S_IFCHR && rdev))  /* (0:0: an overlay's whiteout) */
        if ((w = cgdev_allowed(mode, rdev, DEV_MKNOD)) < 0)
            return w;
    if (dir->ops) {
        if (dir_lookup(dir, name, len, &ip) == 0)
            return -EEXIST;
        int pr = writable(m);
        if (pr < 0 || (pr = may(dir, 3)) < 0)
            return pr;
        pr = dir->ops->create(dir, name, len, acl_new_mode(dir, mode), rdev, 0, &ip);
        if (pr == 0)
            owned(dir, ip, name, len);
        return pr;
    }
    int r = fs_create(cwd, path, mode, &ip);
    if (r < 0)
        return r;
    ip->rdev = rdev;
    return 0;
}

void fs_changed(struct inode *ip)
{
    fs_stamp(ip, FS_CTIME);             /* (chmod, chown, utimensat, an attribute) */
    if (ip->ops && ip->ops->changed)
        ip->ops->changed(ip);
    fsn_inode(ip, FSN_ATTRIB);
}

/* p is top or below it, mounts crossed */
int fs_path_under(struct path p, struct path top)
{
    if (!p.mnt)
        p.mnt = mount_find(p.ip);
    if (!top.mnt)
        top.mnt = mount_find(top.ip);
    for (int n = 0; n < 4096; n++) {
        if (same(p, top))
            return 1;
        if (mount_up(&p))
            continue;
        if (!p.ip->parent || p.ip->parent == p.ip || mount_is_top(p))
            return 0;
        p.ip = p.ip->parent;
    }
    return 0;
}

/* An inode nothing reaches any more (no name, no open file, no
   process's directory): its memory back. The caller knows. A disk
   filesystem's has given its blocks and cached pages back already. */
void fs_inode_free(struct inode *ip)
{
    /* (not fs_truncate: a memfd sealed against shrinking would keep its
       pages for good, and read-only memory would be copied to be freed) */
    if (!ip->ops)
        drop_pages(ip, 0);
    kfree(ip->pages);
    kfree(ip->mdirty);
    kfree(ip->fsdata);
    kfree(ip->link);
    kfree(ip->dname);
    xattr_drop(ip);
    kfree(ip->acl[0]);
    kfree(ip->acl[1]);
    if (!ip->ops && ip->dparent)
        fs_named(ip, 0);                /* (its directory, removed before it: that goes too) */
    kfree(ip);
}

/* A RAM filesystem whose last mount is gone: every name in it goes, and
   with it what nothing else holds (a file still mapped goes with its last
   mapping, and then its directory). From the top, its own parent. */
void fs_tree_free(struct inode *top)
{
    struct inode *dir = top;
    for (;;) {
        struct dentry *d = dir->children;
        if (!d) {
            if (dir == top)
                break;
            dir = dir->parent;          /* (dir, now empty, is the first there) */
            d = dir->children;
        } else if ((d->inode->mode & S_IFMT) == S_IFDIR && d->inode->children) {
            /* it is taken up again as the first of its parent */
            dir = d->inode;
            continue;
        }
        struct inode *ip = d->inode;
        dir->children = d->next;
        kfree(d->name);
        kfree(d);
        ip->nlink = (ip->mode & S_IFMT) == S_IFDIR ? 0 : ip->nlink - 1;
        if (ip->nlink == 0 && !ip->opens && ip->gone)
            ip->gone(ip);
        inode_reclaim(ip);
    }
    top->nlink = 0;
    inode_reclaim(top);
}

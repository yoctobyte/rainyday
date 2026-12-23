/* Extended attributes: the checks every filesystem shares (Linux's
   fs/xattr.c), and their keeping for the RAM filesystems (as tmpfs keeps
   them). A disk filesystem keeps its own through its ops.

   The namespaces: user.* (regular files and directories, under the file's
   read and write permission; on a sticky directory only its owner
   writes), trusted.* (CAP_SYS_ADMIN, or not seen at all), security.*
   (anyone reads; writing takes CAP_SYS_ADMIN, or for security.capability
   CAP_SETFCAP). system.posix_acl_* are POSIX ACLs (fs/acl.c); other
   system.* names are EOPNOTSUPP. The kernel's
   own filesystems (proc, sys, devpts, mqueue) keep none. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"

struct xattr {
    struct xattr *next;
    char *name;
    size_t size;
    char *value;
};

#define NS_USER     1
#define NS_TRUSTED  2
#define NS_SECURITY 3
#define NS_SYSTEM   4

#define CAP_SETFCAP 31

static int starts(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* the namespace of a full name; -EOPNOTSUPP (unknown), -EINVAL (nothing
   after the prefix) */
int xattr_ns(const char *name)
{
    static const struct { const char *p; int ns; } spaces[] = {
        { "user.", NS_USER }, { "trusted.", NS_TRUSTED },
        { "security.", NS_SECURITY }, { "system.", NS_SYSTEM },
    };
    for (unsigned i = 0; i < sizeof spaces / sizeof spaces[0]; i++)
        if (starts(name, spaces[i].p))
            return name[strlen(spaces[i].p)] ? spaces[i].ns : -EINVAL;
    return -EOPNOTSUPP;
}

/* may the current process read (write: change) this attribute of ip? */
static int permitted(struct inode *ip, const char *name, int ns, int write)
{
    uint32_t type = ip->mode & S_IFMT;
    if (ns == NS_SYSTEM)
        return 0;                       /* (an ACL: its own checks) */
    if (ns == NS_SECURITY) {
        if (!write)
            return 0;
        if (strcmp(name, "security.capability") == 0)
            return capable(CAP_SETFCAP) ? 0 : -EPERM;
        return capable(CAP_SYS_ADMIN) ? 0 : -EPERM;
    }
    if (ns == NS_TRUSTED) {
        if (!capable(CAP_SYS_ADMIN))
            return write ? -EPERM : -ENODATA;
        return may(ip, write ? 2 : 4);
    }
    if (ns == NS_USER) {
        if (type != S_IFREG && type != S_IFDIR)
            return write ? -EPERM : -ENODATA;
        if (type == S_IFDIR && (ip->mode & S_ISVTX) && write && !owner_or_root(ip))
            return -EPERM;
    }
    return may(ip, write ? 2 : 4);
}

/* where attributes are kept: a disk filesystem's own, or a RAM one's */
static int kept(struct inode *ip)
{
    if (ip->ops)
        return ip->ops->getxattr != 0;
    return mount_keeps_xattrs(ip);
}

/* ---- in RAM ---- */

static struct xattr *ram_find(struct inode *ip, const char *name)
{
    for (struct xattr *x = ip->xattrs; x; x = x->next)
        if (strcmp(x->name, name) == 0)
            return x;
    return 0;
}

static long ram_get(struct inode *ip, const char *name, void *buf, size_t size)
{
    struct xattr *x = ram_find(ip, name);
    if (!x)
        return -ENODATA;
    if (size) {
        if (x->size > size)
            return -ERANGE;
        memcpy(buf, x->value, x->size);
    }
    return (long)x->size;
}

static int ram_set(struct inode *ip, const char *name, const void *val, size_t size, int flags)
{
    struct xattr **pp = &ip->xattrs, *x;
    while ((x = *pp) && strcmp(x->name, name) != 0)
        pp = &x->next;
    if (!val) {                         /* removing */
        if (!x)
            return -ENODATA;
        *pp = x->next;
        kfree(x->name);
        kfree(x->value);
        kfree(x);
        return 0;
    }
    if (x && (flags & XATTR_CREATE))
        return -EEXIST;
    if (!x && (flags & XATTR_REPLACE))
        return -ENODATA;
    char *v = kmalloc(size ? size : 1);
    if (!v)
        return -ENOMEM;
    memcpy(v, val, size);
    if (x) {
        kfree(x->value);
        x->value = v;
        x->size = size;
        return 0;
    }
    x = kmalloc(sizeof *x);
    char *n = kstrdup(name);
    if (!x || !n) {
        kfree(x);
        kfree(n);
        kfree(v);
        return -ENOMEM;
    }
    x->name = n;
    x->value = v;
    x->size = size;
    x->next = 0;
    *pp = x;                            /* at the end: listed in the order made */
    return 0;
}

static long ram_list(struct inode *ip, char *buf, size_t size)
{
    size_t len = 0;
    for (struct xattr *x = ip->xattrs; x; x = x->next) {
        size_t n = strlen(x->name) + 1;
        if (size) {
            if (len + n > size)
                return -ERANGE;
            memcpy(buf + len, x->name, n);
        }
        len += n;
    }
    return (long)len;
}

/* ---- for the kernel itself ---- */

long xattr_get_kernel(struct inode *ip, const char *name, void *buf, size_t size)
{
    if (!kept(ip))
        return -EOPNOTSUPP;
    return ip->ops ? ip->ops->getxattr(ip, name, buf, size) : ram_get(ip, name, buf, size);
}

/* the names as kept, unchecked */
long xattr_list_kernel(struct inode *ip, char *buf, size_t size)
{
    if (!kept(ip))
        return 0;
    return ip->ops ? ip->ops->listxattr(ip, buf, size) : ram_list(ip, buf, size);
}

/* A regular file written, truncated or given to another owner carries no
   privilege on: set-user-id goes, set-group-id with group execute goes
   (a writer with CAP_FSETID keeps both; a chown never does), and so does
   security.capability. */
void file_kill_privs(struct inode *ip, int chown)
{
    if ((ip->mode & S_IFMT) != S_IFREG)
        return;
    uint32_t bits = S_ISUID | ((ip->mode & 010) ? S_ISGID : 0);
    if ((ip->mode & bits) && (chown || !capable(CAP_FSETID))) {
        ip->mode &= ~bits;
        fs_changed(ip);
    }
    if (ip->nosec)
        return;
    if (kept(ip) && xattr_get_kernel(ip, "security.capability", 0, 0) >= 0) {
        int r = ip->ops ? ip->ops->setxattr(ip, "security.capability", 0, 0, 0)
                        : ram_set(ip, "security.capability", 0, 0, 0);
        if (r < 0)
            return;
    }
    ip->nosec = 1;
}

/* write an attribute where ip keeps them, no checks (val 0: remove) */
int xattr_store(struct inode *ip, const char *name, const void *val, size_t size)
{
    if (!kept(ip))
        return -EOPNOTSUPP;
    return ip->ops ? ip->ops->setxattr(ip, name, val, size, 0) : ram_set(ip, name, val, size, 0);
}

/* ---- what the system calls use ---- */

/* a pipe or socket with no file behind it: keeps none, but answers as
   the checks do for a file that is neither regular nor a directory */
int xattr_anon(const char *name, int write)
{
    int ns = xattr_ns(name);
    if (ns == NS_USER)
        return write ? -EPERM : -ENODATA;
    if (ns == NS_TRUSTED && !capable(CAP_SYS_ADMIN))
        return write ? -EPERM : -ENODATA;
    if (ns == NS_SECURITY && write && !capable(strcmp(name, "security.capability") == 0 ?
                                                CAP_SETFCAP : CAP_SYS_ADMIN))
        return -EPERM;
    return ns < 0 ? ns : -EOPNOTSUPP;
}

long xattr_get(struct inode *ip, const char *name, void *buf, size_t size)
{
    int ns = xattr_ns(name);
    int r = permitted(ip, name, ns, 0);     /* (first, as Linux: then the name) */
    if (r < 0)
        return r;
    if (ns < 0)
        return ns;
    if (!kept(ip) || (ns == NS_SYSTEM && acl_type(name) < 0))
        return -EOPNOTSUPP;
    if (ns == NS_SYSTEM)
        return acl_xattr_get(ip, acl_type(name), buf, size);
    return ip->ops ? ip->ops->getxattr(ip, name, buf, size) : ram_get(ip, name, buf, size);
}

/* val 0: remove it */
int xattr_set(struct inode *ip, const char *name, const void *val, size_t size, int flags)
{
    int ns = xattr_ns(name);
    int r = permitted(ip, name, ns, 1);
    if (r < 0)
        return r;
    if (ns < 0)
        return ns;
    if (!kept(ip) || (ns == NS_SYSTEM && acl_type(name) < 0))
        return -EOPNOTSUPP;
    if (ns == NS_SYSTEM) {
        r = acl_xattr_set(ip, acl_type(name), val, size);
        if (r == 0)
            fsn_inode(ip, FSN_ATTRIB);
        return r;
    }
    r = ip->ops ? ip->ops->setxattr(ip, name, val, size, flags) : ram_set(ip, name, val, size, flags);
    if (r == 0) {
        if (strcmp(name, "security.capability") == 0)
            ip->nosec = 0;
        fsn_inode(ip, FSN_ATTRIB);
    }
    return r;
}

/* the names, NUL after each; trusted.* only for CAP_SYS_ADMIN */
long xattr_list(struct inode *ip, char *buf, size_t size)
{
    if (!kept(ip))
        return 0;                       /* nothing to list, as Linux says it */
    char *all = kmalloc(XATTR_LIST_MAX);
    if (!all)
        return -ENOMEM;
    long n = ip->ops ? ip->ops->listxattr(ip, all, XATTR_LIST_MAX)
                     : ram_list(ip, all, XATTR_LIST_MAX);
    if (n < 0) {
        kfree(all);
        return n == -ERANGE ? -E2BIG : n;
    }
    int admin = capable(CAP_SYS_ADMIN);
    size_t len = 0;
    for (long at = 0; at < n;) {
        size_t k = strlen(all + at) + 1;
        if (admin || xattr_ns(all + at) != NS_TRUSTED) {
            if (size && len + k > size) {
                kfree(all);
                return -ERANGE;
            }
            if (size)
                memcpy(buf + len, all + at, k);
            len += k;
        }
        at += (long)k;
    }
    kfree(all);
    return (long)len;
}

void xattr_drop(struct inode *ip)
{
    struct xattr *x = ip->xattrs, *next;
    for (; x; x = next) {
        next = x->next;
        kfree(x->name);
        kfree(x->value);
        kfree(x);
    }
    ip->xattrs = 0;
}

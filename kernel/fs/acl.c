/* POSIX ACLs (Linux's fs/posix_acl.c): system.posix_acl_access says who
   may do what with a file beyond its owner, owning group and others;
   system.posix_acl_default on a directory is what is made in it starts
   with. Both are kept as extended attributes in their xattr form (a disk
   filesystem turns them into its own), wherever extended attributes are
   kept, and cached on the inode once read.

   The xattr form: a 32-bit version (2), then entries of a 16-bit tag, a
   16-bit permission (rwx as 4, 2, 1) and a 32-bit id (for a named user or
   group; -1 for the others). */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"

#define ACL_VERSION 2
#define NOID 0xFFFFFFFFu

static const char *const names[2] = { "system.posix_acl_access", "system.posix_acl_default" };

/* which one a full attribute name is: ACL_ACCESS, ACL_DEFAULT, or -1 */
int acl_type(const char *name)
{
    for (int t = 0; t < 2; t++)
        if (strcmp(name, names[t]) == 0)
            return t;
    return -1;
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

/* from the xattr form: *out 0 for none (no entries); -EINVAL, -EOPNOTSUPP */
static int from_xattr(const uint8_t *v, size_t size, struct pacl **out)
{
    *out = 0;
    if (!v || size == 0)
        return 0;
    if (size < 4)
        return -EINVAL;
    if (get32(v) != ACL_VERSION)
        return -EOPNOTSUPP;
    if ((size - 4) % 8)
        return -EINVAL;
    int n = (int)((size - 4) / 8);
    if (n == 0)
        return 0;
    struct pacl *a = kmalloc(sizeof *a + (size_t)n * sizeof a->e[0]);
    if (!a)
        return -ENOMEM;
    a->n = n;
    for (int i = 0; i < n; i++) {
        const uint8_t *e = v + 4 + 8 * i;
        a->e[i].tag = (uint16_t)(e[0] | e[1] << 8);
        a->e[i].perm = (uint16_t)(e[2] | e[3] << 8);
        switch (a->e[i].tag) {
        case ACL_USER_OBJ: case ACL_GROUP_OBJ: case ACL_MASK: case ACL_OTHER:
            a->e[i].id = NOID;
            break;
        case ACL_USER: case ACL_GROUP:
            a->e[i].id = get32(e + 4);
            break;
        default:
            kfree(a);
            return -EINVAL;
        }
    }
    *out = a;
    return 0;
}

static size_t xattr_size(const struct pacl *a)
{
    return 4 + 8 * (size_t)a->n;
}

static void to_xattr(const struct pacl *a, uint8_t *v)
{
    put32(v, ACL_VERSION);
    for (int i = 0; i < a->n; i++) {
        uint8_t *e = v + 4 + 8 * i;
        e[0] = (uint8_t)a->e[i].tag, e[1] = (uint8_t)(a->e[i].tag >> 8);
        e[2] = (uint8_t)a->e[i].perm, e[3] = (uint8_t)(a->e[i].perm >> 8);
        put32(e + 4, a->e[i].id);
    }
}

/* the one form Linux takes: the owner, named users, the owning group,
   named groups, the mask (needed when there is a named one), others */
static int valid(const struct pacl *a)
{
    enum { S_UOBJ = 1, S_USER, S_GROUP, S_OTHER, S_DONE };
    int state = S_UOBJ, needs_mask = 0;
    for (int i = 0; i < a->n; i++) {
        if (a->e[i].perm & ~7)
            return -EINVAL;
        switch (a->e[i].tag) {
        case ACL_USER_OBJ:
            if (state != S_UOBJ)
                return -EINVAL;
            state = S_USER;
            break;
        case ACL_USER:
            if (state != S_USER || a->e[i].id == NOID)
                return -EINVAL;
            needs_mask = 1;
            break;
        case ACL_GROUP_OBJ:
            if (state != S_USER)
                return -EINVAL;
            state = S_GROUP;
            break;
        case ACL_GROUP:
            if (state != S_GROUP || a->e[i].id == NOID)
                return -EINVAL;
            needs_mask = 1;
            break;
        case ACL_MASK:
            if (state != S_GROUP)
                return -EINVAL;
            state = S_OTHER;
            break;
        case ACL_OTHER:
            if (state == S_OTHER || (state == S_GROUP && !needs_mask)) {
                state = S_DONE;
                break;
            }
            return -EINVAL;
        default:
            return -EINVAL;
        }
    }
    return state == S_DONE ? 0 : -EINVAL;
}

static struct pacl *clone(const struct pacl *a)
{
    size_t n = sizeof *a + (size_t)a->n * sizeof a->e[0];
    struct pacl *c = kmalloc(n);
    if (c)
        memcpy(c, a, n);
    return c;
}

/* ---- kept on the inode ---- */

static void cache(struct inode *ip, int type, struct pacl *a)
{
    if (ip->acl[type] != a)
        kfree(ip->acl[type]);
    ip->acl[type] = a;
    ip->acl_known |= (uint8_t)(1 << type);
}

/* ip's ACL of this type, or 0 (none, or not kept here); ip keeps it */
static struct pacl *get(struct inode *ip, int type)
{
    if (ip->acl_known & (1 << type))
        return ip->acl[type];
    struct pacl *a = 0;
    long n = xattr_get_kernel(ip, names[type], 0, 0);
    if (n > 0) {
        uint8_t *v = kmalloc((size_t)n);
        if (!v)
            return 0;                   /* (not known: tried again) */
        n = xattr_get_kernel(ip, names[type], v, (size_t)n);
        if (n > 0 && (from_xattr(v, (size_t)n, &a) < 0 || (a && valid(a) < 0))) {
            kfree(a);
            a = 0;                      /* a broken one: as none */
        }
        kfree(v);
    }
    cache(ip, type, a);
    return a;
}

/* write a (0: remove it) to where ip keeps attributes */
static int store(struct inode *ip, int type, struct pacl *a)
{
    int r;
    if (!a) {
        r = xattr_store(ip, names[type], 0, 0);
        if (r == -ENODATA)
            r = 0;
    } else {
        size_t n = xattr_size(a);
        uint8_t *v = kmalloc(n);
        if (!v)
            return -ENOMEM;
        to_xattr(a, v);
        r = xattr_store(ip, names[type], v, n);
        kfree(v);
    }
    if (r == 0)
        cache(ip, type, a);
    return r;
}

/* the mode bits an ACL says, into *mode; 0 if the mode says all of it */
static int equiv_mode(const struct pacl *a, uint32_t *mode)
{
    uint32_t m = 0;
    int not_equiv = 0;
    for (int i = 0; i < a->n; i++)
        switch (a->e[i].tag) {
        case ACL_USER_OBJ:
            m |= (uint32_t)(a->e[i].perm & 7) << 6;
            break;
        case ACL_GROUP_OBJ:
            m |= (uint32_t)(a->e[i].perm & 7) << 3;
            break;
        case ACL_OTHER:
            m |= a->e[i].perm & 7;
            break;
        case ACL_MASK:
            m = (m & ~070u) | (uint32_t)(a->e[i].perm & 7) << 3;
            not_equiv = 1;
            break;
        default:
            not_equiv = 1;
        }
    *mode = (*mode & ~0777u) | m;
    return not_equiv;
}

/* ---- what the rest of the kernel asks ---- */

/* may the current process (not the file's owner) do mask with ip, by its
   ACL? 0, -EACCES, or -EAGAIN: no ACL, the mode decides */
int acl_permission(struct inode *ip, int mask)
{
    if ((ip->mode & S_IFMT) == S_IFLNK)
        return -EAGAIN;
    struct pacl *a = get(ip, ACL_ACCESS);
    if (!a)
        return -EAGAIN;
    struct proc *p = current;
    uint16_t want = (uint16_t)mask, limit = 7;
    for (int i = 0; i < a->n; i++)
        if (a->e[i].tag == ACL_MASK)
            limit = a->e[i].perm;
    int found = 0;
    for (int i = 0; i < a->n; i++) {
        uint16_t perm = a->e[i].perm;
        switch (a->e[i].tag) {
        case ACL_USER_OBJ:
            if (p->fsuid == ip->uid)
                return (perm & want) == want ? 0 : -EACCES;
            break;
        case ACL_USER:
            if (p->fsuid == a->e[i].id)
                return (perm & limit & want) == want ? 0 : -EACCES;
            break;
        case ACL_GROUP_OBJ:
        case ACL_GROUP: {
            uint32_t gid = a->e[i].tag == ACL_GROUP_OBJ ? ip->gid : a->e[i].id;
            if (in_group(gid)) {
                found = 1;
                if ((perm & limit & want) == want)
                    return 0;
            }
            break;
        }
        case ACL_OTHER:
            if (found)
                return -EACCES;
            return (perm & want) == want ? 0 : -EACCES;
        }
    }
    return -EACCES;
}

/* the mode a new file in dir gets: the umask is applied (when the caller
   asked, with S_UMASK) unless dir has a default ACL */
uint32_t acl_new_mode(struct inode *dir, uint32_t mode)
{
    /* set-gid and group-executable in a set-gid directory, whose group the
       file gets, by one not of that group: not set-gid (before the umask,
       which may take the group's x), as Linux's mode_strip_sgid. Anyone who
       may write there made himself a program of that group */
    if (current && dir && (mode & (S_ISGID | 010)) == (S_ISGID | 010) && (mode & S_IFMT) != S_IFDIR &&
        (dir->mode & S_ISGID) && !in_group(dir->gid) && !capable(CAP_FSETID))
        mode &= ~(uint32_t)S_ISGID;
    if (!(mode & S_UMASK))
        return mode;
    mode &= ~(uint32_t)S_UMASK;
    if (!current || ((mode & S_IFMT) != S_IFLNK && dir && get(dir, ACL_DEFAULT)))
        return mode;
    return mode & ~current->umask;
}

/* a new file ip in dir: from dir's default ACL, its access ACL (masked by
   the mode it was made with, and the mode by it) and, a directory, the
   same default ACL */
void acl_inherit(struct inode *dir, struct inode *ip)
{
    if (!dir || (ip->mode & S_IFMT) == S_IFLNK)
        return;
    struct pacl *d = get(dir, ACL_DEFAULT);
    if (!d) {
        cache(ip, ACL_ACCESS, 0);
        cache(ip, ACL_DEFAULT, 0);
        return;
    }
    struct pacl *a = clone(d);
    if (!a)
        return;
    uint32_t mode = ip->mode;
    struct pacl_entry *group = 0, *mask = 0;
    int not_equiv = 0;
    for (int i = 0; i < a->n; i++) {
        struct pacl_entry *e = &a->e[i];
        switch (e->tag) {
        case ACL_USER_OBJ:
            e->perm &= (uint16_t)((mode >> 6) & 7);
            mode &= ((uint32_t)e->perm << 6) | ~0700u;
            break;
        case ACL_USER:
        case ACL_GROUP:
            not_equiv = 1;
            break;
        case ACL_GROUP_OBJ:
            group = e;
            break;
        case ACL_OTHER:
            e->perm &= (uint16_t)(mode & 7);
            mode &= e->perm | ~07u;
            break;
        case ACL_MASK:
            mask = e;
            not_equiv = 1;
            break;
        }
    }
    struct pacl_entry *g = mask ? mask : group;
    if (g) {
        g->perm &= (uint16_t)((mode >> 3) & 7);
        mode &= ((uint32_t)g->perm << 3) | ~070u;
    }
    ip->mode = mode;
    if ((ip->mode & S_IFMT) == S_IFDIR) {
        struct pacl *dd = clone(d);
        if (dd && store(ip, ACL_DEFAULT, dd) < 0)
            kfree(dd);
    } else {
        cache(ip, ACL_DEFAULT, 0);
    }
    if (!not_equiv || store(ip, ACL_ACCESS, a) < 0) {
        kfree(a);
        cache(ip, ACL_ACCESS, 0);
    }
}

/* chmod: the ACL follows the mode (owner, mask or else owning group,
   others) */
void acl_chmod(struct inode *ip)
{
    if ((ip->mode & S_IFMT) == S_IFLNK)
        return;
    struct pacl *cur = get(ip, ACL_ACCESS);
    if (!cur)
        return;
    struct pacl *a = clone(cur);
    if (!a)
        return;
    struct pacl_entry *group = 0, *mask = 0;
    for (int i = 0; i < a->n; i++) {
        struct pacl_entry *e = &a->e[i];
        if (e->tag == ACL_USER_OBJ)
            e->perm = (uint16_t)((ip->mode >> 6) & 7);
        else if (e->tag == ACL_OTHER)
            e->perm = (uint16_t)(ip->mode & 7);
        else if (e->tag == ACL_GROUP_OBJ)
            group = e;
        else if (e->tag == ACL_MASK)
            mask = e;
    }
    struct pacl_entry *g = mask ? mask : group;
    if (g)
        g->perm = (uint16_t)((ip->mode >> 3) & 7);
    if (store(ip, ACL_ACCESS, a) < 0)
        kfree(a);
}

/* getxattr of one: its xattr form; -ENODATA when there is none */
long acl_xattr_get(struct inode *ip, int type, void *buf, size_t size)
{
    struct pacl *a = get(ip, type);
    if (!a)
        return -ENODATA;
    size_t n = xattr_size(a);
    if (size) {
        if (n > size)
            return -ERANGE;
        to_xattr(a, buf);
    }
    return (long)n;
}

/* setxattr (val 0 or size 0: remove it), for the file's owner */
int acl_xattr_set(struct inode *ip, int type, const void *val, size_t size)
{
    if ((ip->mode & S_IFMT) == S_IFLNK)
        return -EOPNOTSUPP;
    if (type == ACL_DEFAULT && (ip->mode & S_IFMT) != S_IFDIR)
        return val && size ? -EACCES : 0;
    if (!owner_or_root(ip))
        return -EPERM;
    struct pacl *a;
    int r = from_xattr(val, size, &a);
    if (r < 0)
        return r;
    if (a && (r = valid(a)) < 0) {
        kfree(a);
        return r;
    }
    uint32_t mode = ip->mode;
    if (type == ACL_ACCESS && a) {
        if (!equiv_mode(a, &mode)) {
            kfree(a);
            a = 0;
        }
        if (!capable(CAP_FSETID) && !in_group(ip->gid))
            mode &= ~(uint32_t)S_ISGID;
    }
    if ((r = store(ip, type, a)) < 0) {
        kfree(a);
        return r;
    }
    if (mode != ip->mode) {
        ip->mode = mode;
        fs_changed(ip);
    }
    return 0;
}

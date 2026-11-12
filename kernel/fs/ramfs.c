/* Gibux: the RAM filesystem. Directories hold a list of entries; regular
   files hold an array of physical frames. Errors are negative errno values. */
#include "../fs.h"
#include "../mm.h"
#include "../kmalloc.h"
#include "../errno.h"
#include "../lib/string.h"

#define NAME_MAX 255
#define SYMLINK_DEPTH 8

static struct inode *root;
static uint64_t next_ino = 1;

static struct inode *inode_new(uint32_t mode)
{
    struct inode *ip = kzalloc(sizeof *ip);
    if (!ip)
        return 0;
    ip->ino = next_ino++;
    ip->mode = mode;
    ip->nlink = 1;
    return ip;
}

void fs_init(void)
{
    root = inode_new(S_IFDIR | 0755);
    root->parent = root;
}

struct inode *fs_root(void)
{
    return root;
}

static struct dentry *dir_find(struct inode *dir, const char *name, size_t len)
{
    for (struct dentry *d = dir->children; d; d = d->next)
        if (strlen(d->name) == len && memcmp(d->name, name, len) == 0)
            return d;
    return 0;
}

static int dir_add(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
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
    d->next = dir->children;
    dir->children = d;
    if ((ip->mode & S_IFMT) == S_IFDIR)
        ip->parent = dir;
    return 0;
}

/* Walk path from cwd (or the root, if absolute). With want_parent, stop at
   the last component: *out is its directory, *last and *last_len the name. */
static int walk(struct inode *cwd, const char *path, int want_parent, int depth,
                struct inode **out, const char **last, size_t *last_len)
{
    if (!*path)
        return -ENOENT;
    struct inode *ip = (*path == '/') ? root : cwd;
    const char *p = path;
    for (;;) {
        while (*p == '/')
            p++;
        if (!*p) {
            if (want_parent)
                return -EISDIR;         /* "/" or "dir/" has no last name */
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
        if ((ip->mode & S_IFMT) != S_IFDIR)
            return -ENOTDIR;
        if (want_parent && !*rest) {
            *out = ip;
            *last = name;
            *last_len = len;
            return 0;
        }
        if (len == 1 && name[0] == '.')
            continue;
        if (len == 2 && name[0] == '.' && name[1] == '.') {
            ip = ip->parent;
            continue;
        }
        struct dentry *d = dir_find(ip, name, len);
        if (!d)
            return -ENOENT;
        struct inode *next = d->inode;
        if ((next->mode & S_IFMT) == S_IFLNK && (*rest || !want_parent)) {
            /* follow: resolve the target relative to the directory holding it */
            if (depth >= SYMLINK_DEPTH)
                return -ELOOP;
            int r = walk(ip, next->link, 0, depth + 1, &next, 0, 0);
            if (r < 0)
                return r;
        }
        ip = next;
    }
}

int fs_lookup(struct inode *cwd, const char *path, struct inode **out)
{
    return walk(cwd, path, 0, 0, out, 0, 0);
}

int fs_create(struct inode *cwd, const char *path, uint32_t mode, struct inode **out)
{
    struct inode *dir;
    const char *name;
    size_t len;
    int r = walk(cwd, path, 1, 0, &dir, &name, &len);
    if (r < 0)
        return r;
    if ((len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.'))
        return -EEXIST;
    struct dentry *d = dir_find(dir, name, len);
    if (d) {
        *out = d->inode;
        return -EEXIST;
    }
    struct inode *ip = inode_new(mode);
    if (!ip)
        return -ENOMEM;
    r = dir_add(dir, name, len, ip);
    if (r < 0) {
        kfree(ip);
        return r;
    }
    *out = ip;
    return 0;
}

int fs_symlink(struct inode *cwd, const char *path, const char *target)
{
    struct inode *ip;
    int r = fs_create(cwd, path, S_IFLNK | 0777, &ip);
    if (r < 0)
        return r;
    ip->link = kstrdup(target);
    ip->size = strlen(target);
    return ip->link ? 0 : -ENOMEM;
}

int fs_unlink(struct inode *cwd, const char *path)
{
    struct inode *dir;
    const char *name;
    size_t len;
    int r = walk(cwd, path, 1, 0, &dir, &name, &len);
    if (r < 0)
        return r;
    struct dentry **link = &dir->children;
    for (; *link; link = &(*link)->next) {
        struct dentry *d = *link;
        if (strlen(d->name) != len || memcmp(d->name, name, len) != 0)
            continue;
        if ((d->inode->mode & S_IFMT) == S_IFDIR)
            return -EISDIR;
        *link = d->next;
        if (--d->inode->nlink == 0)
            fs_truncate(d->inode, 0);   /* open files keep the inode itself */
        kfree(d->name);
        kfree(d);
        return 0;
    }
    return -ENOENT;
}

long fs_read(struct inode *ip, uint64_t off, void *buf, uint64_t n)
{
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

static int ensure_pages(struct inode *ip, uint64_t npages)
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

long fs_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n)
{
    if (n == 0)
        return 0;
    if (ensure_pages(ip, PAGE_ROUND_UP(off + n) / PAGE_SIZE) < 0)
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
            ip->pages[page] = frame_alloc();
            if (!ip->pages[page])
                return done ? (long)done : -ENOMEM;
        }
        memcpy((char *)P2V(ip->pages[page]) + in, src + done, chunk);
        done += chunk;
    }
    if (off + n > ip->size)
        ip->size = off + n;
    return (long)n;
}

int fs_truncate(struct inode *ip, uint64_t size)
{
    uint64_t keep = PAGE_ROUND_UP(size) / PAGE_SIZE;
    for (uint64_t i = keep; i < ip->npages; i++) {
        if (ip->pages[i]) {
            frame_free(ip->pages[i]);
            ip->pages[i] = 0;
        }
    }
    if (keep < ip->npages)
        ip->npages = keep;
    /* zero the tail of the last kept page, so a later extension reads zeros */
    if (size % PAGE_SIZE && keep && ip->pages[keep - 1])
        memset((char *)P2V(ip->pages[keep - 1]) + size % PAGE_SIZE, 0,
               PAGE_SIZE - size % PAGE_SIZE);
    ip->size = size;
    return 0;
}

int fs_path(struct inode *dir, char *buf, size_t n)
{
    /* collect names from dir up to the root, then write them in order */
    const char *names[64];
    int depth = 0;
    for (struct inode *ip = dir; ip != root && depth < 64; ip = ip->parent) {
        struct inode *parent = ip->parent;
        const char *name = "?";
        for (struct dentry *d = parent->children; d; d = d->next)
            if (d->inode == ip)
                name = d->name;
        names[depth++] = name;
    }
    size_t pos = 0;
    if (depth == 0) {
        if (n < 2)
            return -ERANGE;
        buf[0] = '/';
        buf[1] = 0;
        return 2;
    }
    for (int i = depth - 1; i >= 0; i--) {
        size_t len = strlen(names[i]);
        if (pos + 1 + len + 1 > n)
            return -ERANGE;
        buf[pos++] = '/';
        memcpy(buf + pos, names[i], len);
        pos += len;
    }
    buf[pos++] = 0;
    return (int)pos;
}

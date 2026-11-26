/* Rainyday: filesystems served by a process (FUSE, ticket 0057).

   A server (fuse2fs, ntfs-3g, any libfuse program) opens /dev/fuse and
   mounts with "fd=N,rootmode=M,user_id=U,group_id=G": the mount's root is
   then an inode of this file, and every operation on the filesystem
   becomes a request the kernel queues on that descriptor. The server reads
   a request (a fuse_in_header and the operation's arguments), does it,
   and writes the answer (a fuse_out_header, its error or result). Linux's
   protocol (include/uapi/linux/fuse.h), so those programs run unchanged.

   What the kernel keeps: an inode for each node the server named (by its
   nodeid), with the attributes its answers gave, as ext2 keeps an inode
   cache; each lookup asks the server again (no name cache: the server is
   the truth). A file is opened on the server once, read-write if it lets
   (else read-only), while the kernel has it open; its pages are cached
   only for mappings (programs run from the filesystem), as ext2's.

   A request waits for its answer; nothing but SIGKILL ends the wait (a
   read of a file does not fail with EINTR because a signal came, as on
   Linux), and the server's going (its descriptor closed) ends them all
   with ENOTCONN. INIT goes out when the mount is made and is not waited
   for (the server reads it only once mount(2) returned); other requests
   wait for its answer. Under the kernel lock, as the rest of fs/. */

#include <stdint.h>
#include <linux/fuse.h>
#include "../fuse.h"
#include "../fs.h"
#include "../proc.h"
#include "../mm.h"
#include "../kmalloc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"

#define O_RDONLY  0
#define O_RDWR    2
#define DT_SHIFT  12                    /* a dirent's type: the mode's type bits, shifted */
#define IO_MAX    (128u << 10)          /* the most one READ or WRITE moves */
#define LIST_MAX  (1u << 20)            /* a directory's listing, cached: at most this */
#define NODE_HASH 256

uint32_t fs_new_dev(void);              /* (fs/ramfs.c: an st_dev of its own) */
extern uint64_t boot_epoch;

/* ---- connections and requests ---- */

enum { R_QUEUED, R_SENT, R_DONE };

struct freq {
    struct freq *next;
    uint64_t unique;
    uint32_t opcode;
    char *in;                           /* the header and the arguments */
    uint32_t inlen;
    void *out;                          /* the answer's result goes here (0: dropped) */
    uint32_t outcap, outlen;
    int error;
    int state;
    int abandoned;                      /* its caller was killed: freed when answered */
    int async;                          /* INIT: handled when answered, nobody waits */
};

struct fnode;

struct fconn {
    int dead;                           /* the server went, or the filesystem was unmounted */
    int file_open;                      /* the server's descriptor is open */
    int mounted;                        /* mounted once: kept (its inodes point at it) */
    int initialized;                    /* INIT answered */
    uint32_t minor, io;                 /* the server's protocol, the most one read or write moves */
    uint64_t next_unique;
    struct freq *queue, *queue_tail;    /* for the server to read */
    struct freq *sent;                  /* read by it, the answers to come */
    struct inode *root;
    uint32_t dev;
    struct fnode *nodes[NODE_HASH];
    struct fuse_init_out init;
};

struct fnode {
    struct fconn *c;
    uint64_t nodeid;
    struct inode *ip;
    struct fnode *hnext;
    int hashed;
    uint64_t fh;                        /* open on the server: its handle */
    int open_mode;                      /* 0: not open; O_RDONLY + 1 or O_RDWR + 1 */
    struct proc *holder;                /* the node's lock (the open handle, the cached pages) */
    int depth;
    char *list;                         /* a directory's listing (fuse_dirents), cached */
    uint32_t list_len;
    int list_ok;
    uint64_t at_index;                  /* where the last listing call was: the next one starts there */
    uint32_t at_pos;
};

static struct fs_ops fuse_ops;

static struct fnode *node(struct inode *ip)
{
    return ip->fsdata;
}

static struct fconn *conn(struct inode *ip)
{
    return node(ip)->c;
}

static int killed(void)
{
    return (current->sig_pending & SIGBIT(SIGKILL)) != 0;
}

static void req_free(struct freq *r)
{
    kfree(r->in);
    kfree(r);
}

static void unlink_req(struct freq **list, struct freq **tail, struct freq *r)
{
    struct freq *prev = 0;
    for (struct freq *q = *list; q; prev = q, q = q->next)
        if (q == r) {
            if (prev)
                prev->next = r->next;
            else
                *list = r->next;
            if (tail && *tail == r)
                *tail = prev;
            r->next = 0;
            return;
        }
}

static void init_done(struct fconn *c, struct freq *r);

/* an answer arrived (or the connection ended): its caller goes on */
static void complete(struct fconn *c, struct freq *r)
{
    r->state = R_DONE;
    if (r->async) {
        init_done(c, r);
        req_free(r);
    } else if (r->abandoned) {
        req_free(r);
    } else {
        wakeup(r);
    }
}

/* the server is gone or the filesystem unmounted: every request ends */
static void conn_end(struct fconn *c)
{
    if (c->dead)
        return;
    c->dead = 1;
    struct freq *lists[2] = { c->queue, c->sent };
    c->queue = c->queue_tail = c->sent = 0;
    for (int i = 0; i < 2; i++)
        for (struct freq *r = lists[i], *n; r; r = n) {
            n = r->next;
            r->next = 0;
            r->error = -ENOTCONN;
            complete(c, r);
        }
    wakeup(&c->initialized);
    wakeup(c);
    wakeup(&poll_chan);
}

struct part {
    const void *p;
    uint32_t len;
};

static struct freq *req_new(struct fconn *c, uint32_t op, uint64_t nodeid, const struct part *in, int nin,
                            void *out, uint32_t outcap, long *err)
{
    uint64_t total = sizeof(struct fuse_in_header);
    for (int i = 0; i < nin; i++)
        total += in[i].len;
    *err = -E2BIG;
    if (total > FUSE_DEV_MAX)
        return 0;
    *err = -ENOMEM;
    struct freq *r = kzalloc(sizeof *r);
    char *buf = r ? kmalloc(total) : 0;
    if (!buf) {
        kfree(r);
        return 0;
    }
    struct fuse_in_header *h = (struct fuse_in_header *)buf;
    memset(h, 0, sizeof *h);
    h->len = (uint32_t)total;
    h->opcode = op;
    h->unique = c->next_unique += 2;
    h->nodeid = nodeid;
    h->uid = current ? current->fsuid : 0;
    h->gid = current ? current->fsgid : 0;
    h->pid = current ? (uint32_t)current->tgid : 0;
    char *p = buf + sizeof *h;
    for (int i = 0; i < nin; i++) {
        memcpy(p, in[i].p, in[i].len);
        p += in[i].len;
    }
    r->unique = h->unique;
    r->opcode = op;
    r->in = buf;
    r->inlen = (uint32_t)total;
    r->out = out;
    r->outcap = outcap;
    return r;
}

static void enqueue(struct fconn *c, struct freq *r)
{
    r->state = R_QUEUED;
    r->next = 0;
    if (c->queue_tail)
        c->queue_tail->next = r;
    else
        c->queue = r;
    c->queue_tail = r;
    wakeup(c);
    wakeup(&poll_chan);
}

/* a request and its answer: the result's length (into out, at most outcap), or -errno */
static long call(struct fconn *c, uint32_t op, uint64_t nodeid, const struct part *in, int nin, void *out,
                 uint32_t outcap)
{
    while (!c->initialized && !c->dead) {
        if (killed())
            return -EINTR;
        sleep_nointr(&c->initialized);
    }
    if (c->dead)
        return -ENOTCONN;
    long err;
    struct freq *r = req_new(c, op, nodeid, in, nin, out, outcap, &err);
    if (!r)
        return err;
    enqueue(c, r);
    while (r->state != R_DONE) {
        if (killed()) {
            if (r->state == R_QUEUED) {
                unlink_req(&c->queue, &c->queue_tail, r);
                req_free(r);
            } else {
                r->abandoned = 1;       /* (its answer is dropped when it comes) */
                r->out = 0;
            }
            return -EINTR;
        }
        sleep_nointr(r);
    }
    long res = r->error ? r->error : (long)r->outlen;
    req_free(r);
    return res;
}

/* the same, for a name (NUL-terminated on the way) after the arguments */
static long call_name(struct fconn *c, uint32_t op, uint64_t nodeid, const void *arg, uint32_t arglen,
                      const char *name, size_t len, const char *name2, size_t len2, void *out, uint32_t outcap)
{
    char *n = kmalloc(len + 1 + (name2 ? len2 + 1 : 0));
    if (!n)
        return -ENOMEM;
    memcpy(n, name, len);
    n[len] = 0;
    uint32_t nl = (uint32_t)len + 1;
    if (name2) {
        memcpy(n + nl, name2, len2);
        n[nl + len2] = 0;
        nl += (uint32_t)len2 + 1;
    }
    struct part in[2] = { { arg, arglen }, { n, nl } };
    long r = arg ? call(c, op, nodeid, in, 2, out, outcap) : call(c, op, nodeid, in + 1, 1, out, outcap);
    kfree(n);
    return r;
}

/* ---- the server's side: /dev/fuse ---- */

int fuse_open(struct file **out, int flags)
{
    struct fconn *c = kzalloc(sizeof *c);
    if (!c)
        return -ENOMEM;
    struct file *f = file_new(FILE_FUSE, flags);
    if (!f) {
        kfree(c);
        return -ENOMEM;
    }
    c->file_open = 1;
    f->priv = c;
    *out = f;
    return 0;
}

long fuse_dev_read(struct file *f, void *buf, uint64_t n)
{
    struct fconn *c = f->priv;
    while (!c->queue) {
        if (c->dead)
            return -ENODEV;             /* (unmounted: libfuse's loop ends) */
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_on(c) < 0)
            return -EINTR;
    }
    struct freq *r = c->queue;
    if (n < r->inlen)
        return -EINVAL;                 /* (a buffer smaller than a request: the server's mistake) */
    unlink_req(&c->queue, &c->queue_tail, r);
    memcpy(buf, r->in, r->inlen);
    long len = r->inlen;
    r->state = R_SENT;
    r->next = c->sent;
    c->sent = r;
    return len;
}

long fuse_dev_write(struct file *f, const void *buf, uint64_t n)
{
    struct fconn *c = f->priv;
    struct fuse_out_header h;
    if (n < sizeof h)
        return -EINVAL;
    memcpy(&h, buf, sizeof h);
    if (h.len != n)
        return -EINVAL;
    if (h.unique == 0)
        return (long)n;                 /* a notification: none is understood, all are harmless */
    struct freq *r = c->sent;
    while (r && r->unique != h.unique)
        r = r->next;
    if (!r)
        return -ENOENT;
    unlink_req(&c->sent, 0, r);
    if (h.error) {
        r->error = h.error < 0 && h.error > -4096 ? h.error : -EIO;
    } else {
        uint64_t len = n - sizeof h;
        if (len > r->outcap)
            len = r->outcap;            /* (more than asked for: the rest dropped) */
        if (r->out)
            memcpy(r->out, (const char *)buf + sizeof h, len);
        r->outlen = (uint32_t)len;
    }
    complete(c, r);
    return (long)n;
}

int fuse_dev_poll(struct file *f)
{
    struct fconn *c = f->priv;
    return POLLOUT | (c->queue ? POLLIN : 0) | (c->dead ? POLLERR : 0);
}

void fuse_dev_close(struct file *f)
{
    struct fconn *c = f->priv;
    c->file_open = 0;
    conn_end(c);
    if (!c->mounted)
        kfree(c);                       /* (never mounted: nothing points at it) */
}

/* ---- INIT ---- */

static void init_done(struct fconn *c, struct freq *r)
{
    struct fuse_init_out *o = &c->init;
    if (r->error || r->outlen < FUSE_COMPAT_22_INIT_OUT_SIZE || o->major != FUSE_KERNEL_VERSION ||
        o->minor < 12) {
        kprintf("rainyday: fuse: the server's INIT answer refused (error %d, protocol %u.%u)\n", r->error,
                o->major, o->minor);
        c->initialized = 1;
        conn_end(c);
        return;
    }
    c->minor = o->minor;
    c->io = o->max_write && o->max_write < IO_MAX ? o->max_write : IO_MAX;
    if (c->io < 4096)
        c->io = 4096;
    c->initialized = 1;
    wakeup(&c->initialized);
}

/* ---- nodes: the server's nodeids as inodes ---- */

static uint64_t now_secs(void)
{
    return boot_epoch + ticks / HZ;
}

static void cache_drop(struct inode *ip, uint64_t from)
{
    for (uint64_t i = from; i < ip->npages; i++)
        if (ip->pages[i]) {
            frame_free(ip->pages[i]);
            ip->pages[i] = 0;
        }
    if (from < ip->npages)
        ip->npages = from;
}

static void attr_set(struct inode *ip, const struct fuse_attr *a)
{
    if ((a->mode & S_IFMT) == (ip->mode & S_IFMT) || !ip->mode)
        ip->mode = a->mode;
    ip->ino = a->ino ? a->ino : node(ip)->nodeid;
    ip->uid = a->uid;
    ip->gid = a->gid;
    ip->nlink = a->nlink;
    if (a->size < ip->size)
        cache_drop(ip, (a->size + PAGE_SIZE - 1) / PAGE_SIZE);
    ip->size = a->size;
    ip->mtime = a->mtime;
    ip->blocks = a->blocks;
    ip->rdev = a->rdev;
}

static void dir_changed(struct inode *dir)
{
    node(dir)->list_ok = 0;
}

static int dir_lookup(struct inode *dir, const char *name, size_t len, struct inode **out);
static int dir_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino, uint32_t *mode);

static struct fnode **bucket(struct fconn *c, uint64_t nodeid)
{
    return &c->nodes[(nodeid ^ (nodeid >> 8)) % NODE_HASH];
}

static void unhash(struct fnode *fn)
{
    if (!fn->hashed)
        return;
    struct fnode **pp = bucket(fn->c, fn->nodeid);
    while (*pp && *pp != fn)
        pp = &(*pp)->hnext;
    if (*pp)
        *pp = fn->hnext;
    fn->hashed = 0;
}

static long readlink_of(struct inode *ip);

/* the inode for nodeid (made the first time), its attributes from a */
static struct inode *node_get(struct fconn *c, uint64_t nodeid, const struct fuse_attr *a, int *err)
{
    for (struct fnode *fn = *bucket(c, nodeid); fn; fn = fn->hnext)
        if (fn->nodeid == nodeid) {
            attr_set(fn->ip, a);
            return fn->ip;
        }
    *err = -ENOMEM;
    struct inode *ip = kzalloc(sizeof *ip);
    struct fnode *fn = kzalloc(sizeof *fn);
    if (!ip || !fn) {
        kfree(ip);
        kfree(fn);
        return 0;
    }
    fn->c = c;
    fn->nodeid = nodeid;
    fn->ip = ip;
    ip->fsdata = fn;
    ip->ops = &fuse_ops;
    ip->sb = c;
    ip->dev = c->dev;
    attr_set(ip, a);
    uint32_t type = ip->mode & S_IFMT;
    if (type == S_IFDIR) {
        ip->dyn_lookup = dir_lookup;
        ip->dyn_list = dir_list;
    }
    fn->hnext = *bucket(c, nodeid);
    *bucket(c, nodeid) = fn;
    fn->hashed = 1;
    if (type == S_IFLNK)
        readlink_of(ip);
    return ip;
}

static long readlink_of(struct inode *ip)
{
    char *t = kmalloc(4096);
    if (!t)
        return -ENOMEM;
    long r = call(conn(ip), FUSE_READLINK, node(ip)->nodeid, 0, 0, t, 4095);
    if (r < 0) {
        kfree(t);
        return r;
    }
    t[r] = 0;
    kfree(ip->link);
    ip->link = t;
    return 0;
}

/* where an entry the server named was found (as ext2's lookups set) */
static void found_at(struct inode *dir, struct inode *ip, const char *name, size_t len)
{
    if ((ip->mode & S_IFMT) == S_IFDIR)
        ip->parent = dir;
    ip->dparent = dir;
    if (!ip->dname || strlen(ip->dname) != len || memcmp(ip->dname, name, len) != 0) {
        char *n = kmalloc(len + 1);
        if (n) {
            memcpy(n, name, len);
            n[len] = 0;
            kfree(ip->dname);
            ip->dname = n;
        }
    }
}

/* an entry_out answer: its inode */
static int entry(struct inode *dir, const struct fuse_entry_out *e, long r, const char *name, size_t len,
                 struct inode **out)
{
    if (r < 0)
        return (int)r;
    if (r < (long)sizeof *e || !e->nodeid)
        return -ENOENT;                 /* (nodeid 0: a "negative" entry) */
    int err;
    struct inode *ip = node_get(conn(dir), e->nodeid, &e->attr, &err);
    if (!ip)
        return err;
    found_at(dir, ip, name, len);
    *out = ip;
    return 0;
}

static int dir_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    struct fuse_entry_out e;
    memset(&e, 0, sizeof e);
    long r = call_name(conn(dir), FUSE_LOOKUP, node(dir)->nodeid, 0, 0, name, len, 0, 0, &e, sizeof e);
    return entry(dir, &e, r, name, len, out);
}

/* a directory's listing, read whole (OPENDIR, READDIR until empty, RELEASEDIR) */
static int list_fill(struct inode *dir)
{
    struct fnode *fn = node(dir);
    struct fconn *c = fn->c;
    struct fuse_open_in oi = { O_RDONLY, 0 };
    struct fuse_open_out oo;
    struct part pin = { &oi, sizeof oi };
    long r = call(c, FUSE_OPENDIR, fn->nodeid, &pin, 1, &oo, sizeof oo);
    if (r < 0)
        return (int)r;
    if (r < (long)sizeof oo)
        return -EIO;
    uint32_t cap = 8192, len = 0;
    char *buf = kmalloc(cap);
    uint64_t off = 0;
    int err = buf ? 0 : -ENOMEM;
    while (!err) {
        if (cap - len < 4096) {
            if (cap >= LIST_MAX) {
                err = -E2BIG;
                break;
            }
            char *b = krealloc(buf, cap * 2);
            if (!b) {
                err = -ENOMEM;
                break;
            }
            buf = b;
            cap *= 2;
        }
        struct fuse_read_in ri;
        memset(&ri, 0, sizeof ri);
        ri.fh = oo.fh;
        ri.offset = off;
        ri.size = 4096;
        struct part p = { &ri, sizeof ri };
        r = call(c, FUSE_READDIR, fn->nodeid, &p, 1, buf + len, 4096);
        if (r < 0) {
            err = (int)r;
            break;
        }
        if (r == 0)
            break;
        /* each record whole and in bounds; the next read from the last one's offset */
        uint32_t pos = 0, got = (uint32_t)r;
        while (pos + FUSE_NAME_OFFSET <= got) {
            struct fuse_dirent *d = (struct fuse_dirent *)(buf + len + pos);
            uint64_t sz = FUSE_DIRENT_SIZE(d);
            if (d->namelen == 0 || d->namelen > 255 || pos + sz > got)
                break;
            off = d->off;
            pos += (uint32_t)sz;
        }
        if (pos == 0)
            break;                      /* (nothing whole: the end) */
        len += pos;
    }
    struct fuse_release_in rel;
    memset(&rel, 0, sizeof rel);
    rel.fh = oo.fh;
    struct part pr = { &rel, sizeof rel };
    call(c, FUSE_RELEASEDIR, fn->nodeid, &pr, 1, 0, 0);
    if (err) {
        kfree(buf);
        return err;
    }
    kfree(fn->list);
    fn->list = buf;
    fn->list_len = len;
    fn->list_ok = 1;
    fn->at_index = 0;
    fn->at_pos = 0;
    return 0;
}

static int dot(const struct fuse_dirent *d)
{
    return (d->namelen == 1 && d->name[0] == '.') || (d->namelen == 2 && d->name[0] == '.' && d->name[1] == '.');
}

static int dir_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino, uint32_t *mode)
{
    struct fnode *fn = node(dir);
    if (index == 0 || !fn->list_ok) {   /* (a listing from the start: read anew) */
        if (fn->c->dead || list_fill(dir) < 0)
            return -1;
    }
    uint64_t at = 0;
    uint32_t pos = 0;
    if (index >= fn->at_index) {        /* (going on from the last call) */
        at = fn->at_index;
        pos = fn->at_pos;
    }
    while (pos < fn->list_len) {
        struct fuse_dirent *d = (struct fuse_dirent *)(fn->list + pos);
        uint32_t next = pos + (uint32_t)FUSE_DIRENT_SIZE(d);
        if (dot(d)) {                   /* getdents adds those itself */
            pos = next;
            continue;
        }
        if (at == index) {
            size_t k = d->namelen < n - 1 ? d->namelen : n - 1;
            memcpy(name, d->name, k);
            name[k] = 0;
            *ino = d->ino;
            *mode = (d->type & 017) << DT_SHIFT;
            fn->at_index = at + 1;
            fn->at_pos = next;
            return 0;
        }
        at++;
        pos = next;
    }
    return -1;
}

/* ---- the node's lock, and its open handle on the server ---- */

static void nlock(struct inode *ip)
{
    struct fnode *fn = node(ip);
    while (fn->holder && fn->holder != current)
        sleep_nointr(fn);
    fn->holder = current;
    fn->depth++;
}

static void nunlock(struct inode *ip)
{
    struct fnode *fn = node(ip);
    if (--fn->depth == 0) {
        fn->holder = 0;
        wakeup(fn);
    }
}

static void release_fh(struct inode *ip)
{
    struct fnode *fn = node(ip);
    if (!fn->open_mode)
        return;
    struct fuse_release_in rel;
    memset(&rel, 0, sizeof rel);
    rel.fh = fn->fh;
    rel.flags = (uint32_t)(fn->open_mode - 1);
    struct part p = { &rel, sizeof rel };
    fn->open_mode = 0;
    call(fn->c, FUSE_RELEASE, fn->nodeid, &p, 1, 0, 0);
}

/* open on the server: read-write if it lets (and for writing it must) */
static int ensure_open(struct inode *ip, int write)
{
    struct fnode *fn = node(ip);
    if (fn->open_mode == O_RDWR + 1 || (fn->open_mode && !write))
        return 0;
    release_fh(ip);
    int modes[2] = { O_RDWR, O_RDONLY };
    long r = -EACCES;
    for (int i = 0; i < (write ? 1 : 2); i++) {
        struct fuse_open_in oi = { (uint32_t)modes[i], 0 };
        struct fuse_open_out oo;
        struct part p = { &oi, sizeof oi };
        r = call(fn->c, FUSE_OPEN, fn->nodeid, &p, 1, &oo, sizeof oo);
        if (r >= (long)sizeof oo) {
            fn->fh = oo.fh;
            fn->open_mode = modes[i] + 1;
            return 0;
        }
        if (r >= 0)
            r = -EIO;
        if (r != -EACCES && r != -EROFS && r != -EPERM)
            break;
    }
    return (int)r;
}

/* ---- the operations ---- */

static long server_read(struct inode *ip, uint64_t off, char *buf, uint64_t n)
{
    struct fnode *fn = node(ip);
    uint64_t done = 0;
    while (done < n) {
        uint32_t want = n - done < fn->c->io ? (uint32_t)(n - done) : fn->c->io;
        struct fuse_read_in ri;
        memset(&ri, 0, sizeof ri);
        ri.fh = fn->fh;
        ri.offset = off + done;
        ri.size = want;
        ri.flags = (uint32_t)(fn->open_mode - 1);
        struct part p = { &ri, sizeof ri };
        long r = call(fn->c, FUSE_READ, fn->nodeid, &p, 1, buf + done, want);
        if (r < 0)
            return done ? (long)done : r;
        done += (uint64_t)r;
        if ((uint32_t)r < want)
            break;                      /* the end of the file */
    }
    return (long)done;
}

static long fuse_read(struct inode *ip, uint64_t off, void *buf, uint64_t n)
{
    nlock(ip);
    long r = ensure_open(ip, 0);
    uint64_t done = 0;
    while (r == 0 && done < n) {
        /* a page cached (a program maps it, perhaps changed it): from there */
        uint64_t pos = off + done, pg = pos / PAGE_SIZE;
        if (pg < ip->npages && ip->pages[pg]) {
            if (pos >= ip->size)
                break;
            uint64_t chunk = PAGE_SIZE - pos % PAGE_SIZE;
            if (chunk > n - done)
                chunk = n - done;
            if (chunk > ip->size - pos)
                chunk = ip->size - pos;
            memcpy((char *)buf + done, (char *)P2V(ip->pages[pg]) + pos % PAGE_SIZE, chunk);
            done += chunk;
            continue;
        }
        /* else from the server, up to the next cached page */
        uint64_t end = off + n;
        for (uint64_t q = pg + 1; q < ip->npages && q * PAGE_SIZE < end; q++)
            if (ip->pages[q]) {
                end = q * PAGE_SIZE;
                break;
            }
        long got = server_read(ip, pos, (char *)buf + done, end - pos);
        if (got < 0) {
            r = done ? 0 : got;
            break;
        }
        done += (uint64_t)got;
        if ((uint64_t)got < end - pos)
            break;
    }
    nunlock(ip);
    return r < 0 ? r : (long)done;
}

static long fuse_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n)
{
    nlock(ip);
    struct fnode *fn = node(ip);
    long r = ensure_open(ip, 1);
    uint64_t done = 0;
    while (r == 0 && done < n) {
        uint32_t want = n - done < fn->c->io ? (uint32_t)(n - done) : fn->c->io;
        struct fuse_write_in wi;
        memset(&wi, 0, sizeof wi);
        wi.fh = fn->fh;
        wi.offset = off + done;
        wi.size = want;
        wi.flags = O_RDWR;
        struct fuse_write_out wo;
        struct part p[2] = { { &wi, sizeof wi }, { (const char *)buf + done, want } };
        long w = call(fn->c, FUSE_WRITE, fn->nodeid, p, 2, &wo, sizeof wo);
        if (w >= 0 && w < (long)sizeof wo)
            w = -EIO;
        if (w < 0) {
            r = done ? 0 : w;
            break;
        }
        uint32_t wrote = wo.size < want ? wo.size : want;
        /* the cached pages it covers take it too */
        for (uint64_t at = 0; at < wrote;) {
            uint64_t pos = off + done + at, pg = pos / PAGE_SIZE;
            uint64_t chunk = PAGE_SIZE - pos % PAGE_SIZE;
            if (chunk > wrote - at)
                chunk = wrote - at;
            if (pg < ip->npages && ip->pages[pg])
                memcpy((char *)P2V(ip->pages[pg]) + pos % PAGE_SIZE, (const char *)buf + done + at, chunk);
            at += chunk;
        }
        done += wrote;
        if (wrote < want)
            break;
    }
    if (done) {
        if (off + done > ip->size)
            ip->size = off + done;
        ip->mtime = now_secs();
    }
    nunlock(ip);
    return r < 0 ? r : (long)done;
}

static int setattr(struct inode *ip, struct fuse_setattr_in *si)
{
    struct fnode *fn = node(ip);
    if (fn->open_mode) {
        si->valid |= FATTR_FH;
        si->fh = fn->fh;
    }
    struct fuse_attr_out ao;
    struct part p = { si, sizeof *si };
    long r = call(fn->c, FUSE_SETATTR, fn->nodeid, &p, 1, &ao, sizeof ao);
    if (r < 0)
        return (int)r;
    if (r >= (long)sizeof ao)
        attr_set(ip, &ao.attr);
    return 0;
}

static int fuse_truncate(struct inode *ip, uint64_t size)
{
    nlock(ip);
    struct fuse_setattr_in si;
    memset(&si, 0, sizeof si);
    si.valid = FATTR_SIZE;
    si.size = size;
    int r = setattr(ip, &si);
    if (r == 0) {
        cache_drop(ip, (size + PAGE_SIZE - 1) / PAGE_SIZE);
        if (size % PAGE_SIZE && size / PAGE_SIZE < ip->npages && ip->pages[size / PAGE_SIZE])
            memset((char *)P2V(ip->pages[size / PAGE_SIZE]) + size % PAGE_SIZE, 0, PAGE_SIZE - size % PAGE_SIZE);
        ip->size = size;
    }
    nunlock(ip);
    return r;
}

static void fuse_changed(struct inode *ip)
{
    struct fuse_setattr_in si;
    memset(&si, 0, sizeof si);
    si.valid = FATTR_MODE | FATTR_UID | FATTR_GID | FATTR_MTIME;
    si.mode = ip->mode;
    si.uid = ip->uid;
    si.gid = ip->gid;
    si.mtime = ip->mtime;
    uint32_t mode = ip->mode, uid = ip->uid, gid = ip->gid;
    uint64_t mtime = ip->mtime;
    if (setattr(ip, &si) == 0) {        /* (the server's answer may not say all of it back) */
        ip->mode = mode;
        ip->uid = uid;
        ip->gid = gid;
        ip->mtime = mtime;
    }
}

static int fuse_punch(struct inode *ip, uint64_t off, uint64_t len, int zero_range)
{
    nlock(ip);
    struct fnode *fn = node(ip);
    int r = ensure_open(ip, 1);
    if (r == 0) {
        struct fuse_fallocate_in fa;
        memset(&fa, 0, sizeof fa);
        fa.fh = fn->fh;
        fa.offset = off;
        fa.length = len;
        fa.mode = FUSE_FALLOC_KEEP_SIZE | (zero_range ? FUSE_FALLOC_ZERO_RANGE : FUSE_FALLOC_PUNCH_HOLE);
        struct part p = { &fa, sizeof fa };
        long c = call(fn->c, FUSE_FALLOCATE, fn->nodeid, &p, 1, 0, 0);
        r = c == -ENOSYS ? -EOPNOTSUPP : c < 0 ? (int)c : 0;
        if (r == 0)
            cache_drop(ip, off / PAGE_SIZE);    /* (read again from the server when mapped) */
    }
    nunlock(ip);
    return r;
}

static void fuse_released(struct inode *ip)
{
    nlock(ip);
    if (!ip->opens && !ip->execs)
        release_fh(ip);
    if (!ip->nlink && !ip->opens && !ip->execs)
        cache_drop(ip, 0);
    nunlock(ip);
}

static int fuse_create(struct inode *dir, const char *name, size_t len, uint32_t mode, uint32_t rdev,
                       const char *link, struct inode **out)
{
    struct fconn *c = conn(dir);
    uint64_t dn = node(dir)->nodeid;
    struct fuse_entry_out e;
    memset(&e, 0, sizeof e);
    long r;
    uint32_t type = mode & S_IFMT;
    if (type == S_IFDIR) {
        struct fuse_mkdir_in mi = { mode, 0 };
        r = call_name(c, FUSE_MKDIR, dn, &mi, sizeof mi, name, len, 0, 0, &e, sizeof e);
    } else if (type == S_IFLNK) {
        r = call_name(c, FUSE_SYMLINK, dn, 0, 0, name, len, link, strlen(link), &e, sizeof e);
    } else {
        struct fuse_mknod_in mi = { mode, rdev, 0, 0 };
        r = call_name(c, FUSE_MKNOD, dn, &mi, sizeof mi, name, len, 0, 0, &e, sizeof e);
    }
    dir_changed(dir);
    return entry(dir, &e, r, name, len, out);
}

static int fuse_unlink(struct inode *dir, const char *name, size_t len, int isdir)
{
    struct inode *ip = 0;
    dir_lookup(dir, name, len, &ip);    /* (its link count drops: stat shows it) */
    long r = call_name(conn(dir), isdir ? FUSE_RMDIR : FUSE_UNLINK, node(dir)->nodeid, 0, 0, name, len, 0, 0,
                       0, 0);
    dir_changed(dir);
    if (r < 0)
        return (int)r;
    if (ip) {
        if (isdir || ip->nlink <= 1)
            ip->nlink = 0;
        else
            ip->nlink--;
        if (!ip->nlink) {
            unhash(node(ip));           /* (the server may hand its nodeid to a new file) */
            if (!ip->opens && !ip->execs)
                fuse_released(ip);
        }
    }
    return 0;
}

static int fuse_link(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    struct fuse_link_in li = { node(ip)->nodeid };
    struct fuse_entry_out e;
    memset(&e, 0, sizeof e);
    long r = call_name(conn(dir), FUSE_LINK, node(dir)->nodeid, &li, sizeof li, name, len, 0, 0, &e, sizeof e);
    dir_changed(dir);
    struct inode *got;
    return entry(dir, &e, r, name, len, &got);
}

static int fuse_rename(struct inode *odir, const char *oname, size_t olen, struct inode *ndir, const char *nname,
                       size_t nlen)
{
    struct inode *ip = 0, *t = 0;
    dir_lookup(odir, oname, olen, &ip);
    dir_lookup(ndir, nname, nlen, &t);
    struct fuse_rename_in ri = { node(ndir)->nodeid };
    long r = call_name(conn(odir), FUSE_RENAME, node(odir)->nodeid, &ri, sizeof ri, oname, olen, nname, nlen, 0, 0);
    dir_changed(odir);
    dir_changed(ndir);
    if (r < 0)
        return (int)r;
    if (t && t != ip) {
        if ((t->mode & S_IFMT) == S_IFDIR || t->nlink <= 1)
            t->nlink = 0;
        else
            t->nlink--;
        if (!t->nlink)
            unhash(node(t));
    }
    if (ip)
        found_at(ndir, ip, nname, nlen);
    return 0;
}

static long fuse_getxattr(struct inode *ip, const char *name, void *buf, size_t size)
{
    struct fuse_getxattr_in gi = { (uint32_t)size, 0 };
    long r;
    if (!size) {
        struct fuse_getxattr_out go;
        r = call_name(conn(ip), FUSE_GETXATTR, node(ip)->nodeid, &gi, sizeof gi, name, strlen(name), 0, 0, &go,
                      sizeof go);
        if (r >= (long)sizeof go)
            r = go.size;
        else if (r >= 0)
            r = -EIO;
    } else {
        r = call_name(conn(ip), FUSE_GETXATTR, node(ip)->nodeid, &gi, sizeof gi, name, strlen(name), 0, 0, buf,
                      (uint32_t)size);
    }
    return r == -ENOSYS ? -EOPNOTSUPP : r;
}

static int fuse_setxattr(struct inode *ip, const char *name, const void *val, size_t size, int flags)
{
    long r;
    if (!val) {
        r = call_name(conn(ip), FUSE_REMOVEXATTR, node(ip)->nodeid, 0, 0, name, strlen(name), 0, 0, 0, 0);
    } else {
        struct fuse_setxattr_in si = { (uint32_t)size, (uint32_t)flags, 0, 0 };
        size_t nl = strlen(name);
        char *b = kmalloc(nl + 1 + size);
        if (!b)
            return -ENOMEM;
        memcpy(b, name, nl + 1);
        memcpy(b + nl + 1, val, size);
        struct part p[2] = { { &si, FUSE_COMPAT_SETXATTR_IN_SIZE }, { b, (uint32_t)(nl + 1 + size) } };
        r = call(conn(ip), FUSE_SETXATTR, node(ip)->nodeid, p, 2, 0, 0);
        kfree(b);
    }
    return r == -ENOSYS ? -EOPNOTSUPP : (int)(r < 0 ? r : 0);
}

static long fuse_listxattr(struct inode *ip, char *buf, size_t size)
{
    struct fuse_getxattr_in gi = { (uint32_t)size, 0 };
    struct part p = { &gi, sizeof gi };
    long r;
    if (!size) {
        struct fuse_getxattr_out go;
        r = call(conn(ip), FUSE_LISTXATTR, node(ip)->nodeid, &p, 1, &go, sizeof go);
        if (r >= (long)sizeof go)
            r = go.size;
        else if (r >= 0)
            r = -EIO;
    } else {
        r = call(conn(ip), FUSE_LISTXATTR, node(ip)->nodeid, &p, 1, buf, (uint32_t)size);
    }
    return r == -ENOSYS ? 0 : r;        /* (none: an empty list) */
}

/* the page cache: file pages programs map */
static int fuse_getpage(struct inode *ip, uint64_t index, uint64_t *pa)
{
    *pa = 0;
    if (index * PAGE_SIZE >= ip->size)
        return 0;
    nlock(ip);
    int r = 0;
    if (index < ip->npages && ip->pages[index]) {
        *pa = ip->pages[index];
    } else if (fs_ensure_pages(ip, index + 1) < 0) {
        r = -ENOMEM;
    } else {
        uint64_t frame = frame_alloc(); /* zeroed: the tail past the end stays 0 */
        if (!frame)
            r = -ENOMEM;
        else if ((r = ensure_open(ip, 0)) < 0 || server_read(ip, index * PAGE_SIZE, P2V(frame), PAGE_SIZE) < 0) {
            frame_free(frame);
            r = r < 0 ? r : -EIO;
        } else {
            ip->pages[index] = *pa = frame;
        }
    }
    nunlock(ip);
    return r;
}

static int fuse_writeback(struct inode *ip)
{
    nlock(ip);
    int r = 0;
    for (uint64_t i = 0; i < ip->npages && i * PAGE_SIZE < ip->size && r == 0; i++)
        if (ip->pages[i]) {
            uint64_t n = ip->size - i * PAGE_SIZE < PAGE_SIZE ? ip->size - i * PAGE_SIZE : PAGE_SIZE;
            long w = fuse_write(ip, i * PAGE_SIZE, P2V(ip->pages[i]), n);
            r = w < 0 ? (int)w : 0;
        }
    nunlock(ip);
    return r;
}

static struct fs_ops fuse_ops = {
    .create = fuse_create,
    .unlink = fuse_unlink,
    .link = fuse_link,
    .rename = fuse_rename,
    .read = fuse_read,
    .write = fuse_write,
    .truncate = fuse_truncate,
    .punch = fuse_punch,
    .getxattr = fuse_getxattr,
    .setxattr = fuse_setxattr,
    .listxattr = fuse_listxattr,
    .changed = fuse_changed,
    .released = fuse_released,
    .getpage = fuse_getpage,
    .writeback = fuse_writeback,
};

/* ---- mounting ---- */

/* an option's number ("name=123", base 8 for rootmode), or -1 */
static long opt_num(const char *opts, const char *name, int base)
{
    size_t nl = strlen(name);
    for (const char *o = opts; o && *o;) {
        if (strncmp(o, name, nl) == 0 && o[nl] == '=') {
            const char *d = o + nl + 1;
            long v = 0;
            if (*d < '0' || *d > '9')
                return -1;
            while (*d >= '0' && *d < '0' + base && *d <= '9')
                v = v * base + (*d++ - '0');
            return *d && *d != ',' ? -1 : v;
        }
        while (*o && *o != ',')
            o++;
        if (*o == ',')
            o++;
    }
    return -1;
}

int fuse_mount(const char *opts, struct inode **root)
{
    long fd = opt_num(opts, "fd", 10), mode = opt_num(opts, "rootmode", 8);
    long uid = opt_num(opts, "user_id", 10), gid = opt_num(opts, "group_id", 10);
    if (fd < 0 || mode < 0 || uid < 0 || gid < 0)
        return -EINVAL;                 /* (as Linux: all four are needed) */
    struct file *f = fd_get(fd);
    if (!f || f->kind != FILE_FUSE)
        return -EINVAL;
    struct fconn *c = f->priv;
    if (c->mounted || c->dead)
        return -EINVAL;
    c->dev = fs_new_dev();
    struct fuse_attr a;
    memset(&a, 0, sizeof a);
    a.ino = FUSE_ROOT_ID;
    a.mode = (uint32_t)mode;
    a.uid = (uint32_t)uid;
    a.gid = (uint32_t)gid;
    a.nlink = 2;
    a.mtime = now_secs();
    int err;
    struct inode *ip = node_get(c, FUSE_ROOT_ID, &a, &err);
    if (!ip)
        return err;
    /* INIT: answered when the server first reads (after this returns) */
    struct fuse_init_in ii;
    memset(&ii, 0, sizeof ii);
    ii.major = FUSE_KERNEL_VERSION;
    ii.minor = FUSE_KERNEL_MINOR_VERSION;
    ii.max_readahead = IO_MAX;
    ii.flags = FUSE_BIG_WRITES | FUSE_DONT_MASK;
    struct part p = { &ii, sizeof ii };
    long e;
    struct freq *r = req_new(c, FUSE_INIT, 0, &p, 1, &c->init, sizeof c->init, &e);
    if (!r)
        return (int)e;                  /* (the root inode stays: harmless, never reached) */
    r->async = 1;
    c->mounted = 1;
    c->root = ip;
    enqueue(c, r);
    *root = ip;
    return 0;
}

void fuse_umount(struct inode *root)
{
    struct fconn *c = conn(root);
    for (int i = 0; i < NODE_HASH; i++)
        for (struct fnode *fn = c->nodes[i]; fn; fn = fn->hnext)
            if (!fn->ip->opens && !fn->ip->execs)
                cache_drop(fn->ip, 0);
    conn_end(c);                        /* its inodes stay: files may point at them (as ext2's) */
}

int fuse_statfs(struct inode *root, uint64_t *bsize, uint64_t *blocks, uint64_t *bfree, uint64_t *bavail,
                uint64_t *files, uint64_t *ffree)
{
    struct fuse_statfs_out so;
    memset(&so, 0, sizeof so);
    long r = call(conn(root), FUSE_STATFS, node(root)->nodeid, 0, 0, &so, sizeof so);
    if (r < 0)
        return (int)r;
    *bsize = so.st.frsize ? so.st.frsize : so.st.bsize ? so.st.bsize : 4096;
    *blocks = so.st.blocks;
    *bfree = so.st.bfree;
    *bavail = so.st.bavail;
    *files = so.st.files;
    *ffree = so.st.ffree;
    return 0;
}

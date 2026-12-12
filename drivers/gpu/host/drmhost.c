/* drmhost: a DRM driver served to other processes (ticket 0064). The
   kernel side (FreeBSD's LinuxKPI and drm-kmod's DRM, with the driver)
   takes the gated card as gputest does; this process then registers
   /dev/dri/card0 and renderD128 on /dev/dri-host (kernel/dev/dri.c,
   include/uapi/rainyday/drihost.h) and answers the clients' requests:

   - open, release: a file of the kernel side's (bsd_dev_open), one per
     client open;
   - ioctl: the command's number from Linux's form to FreeBSD's, the
     argument copied in and out by the kernel, the pointers inside it
     (DRM's arrays, names) reached through DRIHOST_ACCESS while the call
     is open; FreeBSD's errnos back as Linux's;
   - read: DRM's events, into a buffer here, the bytes in the reply;
   - mmap: the buffer object's memory, which this process holds: its
     memfd (DRIHOST_MAP_FILE), or its VRAM, through the gate's region
     (DRIHOST_MAP_VFIO: the same offset this process mapped it at, the
     write-combining alias for a prefetchable BAR);
   - poll: what a client would see (POLLIN: an event to read), told to
     the kernel when it changes (DRIHOST_READY), looked at when DRM wakes
     its readers (selwakeup's hook).

   Each request is answered on a thread of its own: DRM's calls can wait
   (a vblank, a fence, a read with nothing there yet).

   Environment as gputest's (GPU_VFIO_GROUP, GPU_ROM, GPU_FIRMWARE,
   GPU_VERBOSE); DRM_CARD: N (0); DRM_NOCONSOLE: the kernel's console
   not on the driver's fbdev buffer; DRM_UID, DRM_GID: who it runs as once
   the card is served. `drmhost --ids`: the driver's PCI table.

   PRIME (dma-buf fds between clients): answered here, below. Fences as
   fds: the driver's own way, as in Linux's kernel (kern/file.c's hooks,
   below): a number it gives out is the client's, reserved; a sync_file
   it installs there becomes a fence of the kernel's, signaled when the
   driver's is; a client's fence it looks up becomes one here that stands
   for it. Not yet: foreign dma-bufs imported, userptr. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sys/resource.h>
#include <grp.h>
#include <time.h>
#include <execinfo.h>
#include <rainyday/drihost.h>
#include <linux/sync_file.h>
#include <drm/drm.h>
#include "hc.h"

void bsd_init(void);
void bsd_dev_names(const char *prefix, void (*fn)(void *arg, const char *name), void *arg);
int bsd_pci_attach(const char **why);
int bsd_dev_open(const char *name, int fflags, void **fpp, int (*ua)(void *, void *, void *, size_t, int), void *uctx);
int bsd_file_ioctl(void *fp, unsigned long cmd, void *data, int (*ua)(void *, void *, void *, size_t, int), void *uctx);
int bsd_file_read(void *fp, void *uaddr, size_t len, size_t *got, int (*ua)(void *, void *, void *, size_t, int),
                  void *uctx);
int bsd_file_poll(void *fp, int events);
void bsd_file_close(void *fp);
void bsd_file_hold(void *fp);
int bsd_file_memfd(void *fp, unsigned long long offset, int *fd, size_t *len);
int bsd_file_vmap(void *fp, unsigned long long offset, void **va, size_t *len);
int bsd_console_fb(unsigned long long *pa, unsigned *w, unsigned *h, unsigned *pitch, unsigned *bpp);
void bsd_console_show(void);
void bsd_set_selhook(void (*fn)(void));
int bsd_file_export(void *fp, unsigned handle, void **objp, int *memfd, void **va, size_t *len);
int bsd_file_import(void *fp, void *obj, unsigned *handle);
void bsd_export_drop(void *x);
void *bsd_console_va(void);
void *bsd_fd_take(int fd);
void *bsd_file_fence(void *fp);
int bsd_fence_notify(void *fence, void (*fn)(void *arg, int status), void *arg);
int bsd_fence_stand_in(int *fd, void **fence);
void bsd_fence_signal(void *fence, int status);
struct bsd_fdhooks {                    /* (kern/kern.h's) */
    int (*reserve)(void *uctx, int cloexec);
    void (*fill)(void *uctx, int n, void *fp);
    void (*unreserve)(void *uctx, int n);
    void *(*take)(void *uctx, int n);
};
void bsd_set_fdhooks(const struct bsd_fdhooks *h);

#define B_FREAD 0x0001                  /* FreeBSD's open flags */
#define B_FWRITE 0x0002
#define B_NONBLOCK 0x0004

static int host = -1;                   /* /dev/dri-host */
static int verbose;

/* ---- clients: one per open of the node ---- */

struct client {
    struct client *next;
    uint64_t id;
    void *fp;                           /* the kernel side's open file */
    int refs;                           /* the open itself, and each request in flight */
    int released;
    unsigned events;                    /* what the kernel was last told */
};
static struct client *clients;
static pthread_mutex_t clock_ = PTHREAD_MUTEX_INITIALIZER;

static struct client *client_get(uint64_t id)
{
    pthread_mutex_lock(&clock_);
    struct client *c = clients;
    while (c && c->id != id)
        c = c->next;
    if (c && !c->released)
        c->refs++;
    else
        c = NULL;
    pthread_mutex_unlock(&clock_);
    return c;
}

static void client_put(struct client *c)
{
    pthread_mutex_lock(&clock_);
    int last = --c->refs == 0;
    if (last)
        for (struct client **pp = &clients; *pp; pp = &(*pp)->next)
            if (*pp == c) {
                *pp = c->next;
                break;
            }
    pthread_mutex_unlock(&clock_);
    if (last) {
        bsd_file_close(c->fp);
        free(c);
    }
}

/* ---- the protocol ---- */

static pthread_mutex_t wlock = PTHREAD_MUTEX_INITIALIZER;

/* DRMHOST_PROF=N (0087): every N requests, the mean time of each part of
   serving one to the log: the read, the driver's work, the reply (in ns) */
static long prof_every;
static uint64_t prof_n, prof_read, prof_work, prof_reply, prof_ua, prof_uan, prof_drv, prof_ready;
static __thread uint64_t prof_t;
static uint64_t mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static void reply(uint64_t id, long long result, const void *data, size_t size)
{
    size_t n = sizeof(struct drihost_reply) + size;
    char *b = malloc(n);
    if (!b)
        return;
    struct drihost_reply r = { .id = id, .result = result, .size = (uint32_t)size };
    memcpy(b, &r, sizeof r);
    if (size)
        memcpy(b + sizeof r, data, size);
    uint64_t t0 = prof_every ? mono() : 0;
    if (prof_every && prof_t) {
        __atomic_add_fetch(&prof_work, t0 - prof_t, __ATOMIC_RELAXED);
        prof_t = 0;
    }
    pthread_mutex_lock(&wlock);
    ssize_t w = write(host, b, n);
    pthread_mutex_unlock(&wlock);
    if (prof_every)
        __atomic_add_fetch(&prof_reply, mono() - t0, __ATOMIC_RELAXED);
    if (w != (ssize_t)n && verbose)
        fprintf(stderr, "drmhost: reply %llu: %s\n", (unsigned long long)id, w < 0 ? strerror(errno) : "short");
    free(b);
}

/* FreeBSD's errno as Linux's (the same below 35, where they differ: the
   ones DRM and LinuxKPI give) */
static int lx_errno(int e)
{
    switch (e) {
    case 35: return EAGAIN;             /* (FreeBSD's EAGAIN) */
    case 11: return EDEADLK;
    case 36: return EINPROGRESS;
    case 37: return EALREADY;
    case 40: return EMSGSIZE;
    case 45: return EOPNOTSUPP;
    case 55: return ENOBUFS;
    case 60: return ETIMEDOUT;
    case 62: return ELOOP;
    case 63: return ENAMETOOLONG;
    case 66: return ENOTEMPTY;
    case 78: return ENOSYS;
    case 84: return EOVERFLOW;
    case 85: return ECANCELED;
    case 86: return EILSEQ;
    case 87: return ENODATA;
    case 89: return EBADMSG;
    case 92: return EPROTO;
    case -1: return EINTR;              /* (ERESTART: the client's call is not restarted) */
    case -2: return EINTR;              /* (EJUSTRETURN) */
    default: return e > 0 && e < 35 ? e : EIO;
    }
}

/* Linux's ioctl number to FreeBSD's (the same command; the direction and
   size in FreeBSD's bits) */
static unsigned long bsd_cmd(unsigned long lc, size_t *len, int *in, int *out)
{
    unsigned dir = (lc >> 30) & 3, size = (lc >> 16) & 0x3fff;
    *len = size;
    *in = dir & 1;
    *out = (dir & 2) != 0;
    unsigned long b = lc & 0xffff;
    b |= (unsigned long)(size & 0x1fff) << 16;
    b |= dir == 0 ? 0x20000000ul : 0;   /* IOC_VOID */
    b |= *in ? 0x80000000ul : 0;        /* IOC_IN */
    b |= *out ? 0x40000000ul : 0;       /* IOC_OUT */
    return b;
}

/* the client's memory during its open ioctl (ctx: the request's id) */
static int ua_client(void *ctx, void *uaddr, void *kaddr, size_t len, int out)
{
    struct drihost_access a = { .id = *(uint64_t *)ctx, .addr = (uintptr_t)uaddr, .buf = (uintptr_t)kaddr,
                                .len = len, .write = (uint32_t)out };
    if (!len)
        return 0;
    uint64_t t0 = prof_every ? mono() : 0;
    int r = ioctl(host, DRIHOST_ACCESS, &a) < 0 ? 14 : 0;   /* EFAULT */
    if (prof_every) {
        __atomic_add_fetch(&prof_ua, mono() - t0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&prof_uan, 1, __ATOMIC_RELAXED);
    }
    return r;
}

/* this process's memory (a read's buffer here) */
static int ua_self(void *ctx, void *uaddr, void *kaddr, size_t len, int out)
{
    (void)ctx;
    if (!uaddr)
        return 14;
    if (out)
        memcpy(uaddr, kaddr, len);
    else
        memcpy(kaddr, uaddr, len);
    return 0;
}

/* the client's poll state, told to the kernel when it changed. One at a
   time: a request's thread and the poller each look; unserialised, a look
   taken before an event arrived could reach the kernel after the poller's
   newer one while the cached state kept the newer, so the kernel stayed
   "nothing to read" and no later look saw a change (a client asleep in
   poll for good: kmscube waiting for a flip's event) */
static pthread_mutex_t ready_lock = PTHREAD_MUTEX_INITIALIZER;

static void ready(struct client *c)
{
    pthread_mutex_lock(&ready_lock);
    unsigned ev = (unsigned)bsd_file_poll(c->fp, POLLIN | POLLRDNORM) & (POLLIN | POLLRDNORM);
    if (ev != c->events) {
        c->events = ev;
        struct drihost_ready r = { .client = c->id, .events = ev };
        ioctl(host, DRIHOST_READY, &r);
    }
    pthread_mutex_unlock(&ready_lock);
}

static char card[64], render[64];       /* the kernel side's names ("dri/card0") */

static void do_open(struct drihost_req *q)
{
    const char *name = q->minor >= 128 ? render : card;
    if (!name[0]) {
        reply(q->id, -ENODEV, 0, 0);
        return;
    }
    int ff = 0;
    switch (q->flags & O_ACCMODE) {
    case O_RDONLY: ff = B_FREAD; break;
    case O_WRONLY: ff = B_FWRITE; break;
    default: ff = B_FREAD | B_FWRITE; break;
    }
    if (q->flags & O_NONBLOCK)
        ff |= B_NONBLOCK;
    struct client *c = calloc(1, sizeof *c);
    if (!c) {
        reply(q->id, -ENOMEM, 0, 0);
        return;
    }
    uint64_t id = q->id;
    int e = bsd_dev_open(name, ff, &c->fp, ua_client, &id);
    if (e) {
        free(c);
        reply(q->id, -lx_errno(e), 0, 0);
        return;
    }
    c->id = q->client;
    c->refs = 1;
    pthread_mutex_lock(&clock_);
    c->next = clients;
    clients = c;
    pthread_mutex_unlock(&clock_);
    if (verbose)
        fprintf(stderr, "drmhost: client %llu (pid %d) opened %s\n", (unsigned long long)c->id, q->pid, name);
    reply(q->id, 0, 0, 0);
}

static void do_release(struct drihost_req *q)
{
    pthread_mutex_lock(&clock_);
    struct client *c = clients;
    while (c && c->id != q->client)
        c = c->next;
    if (c && !c->released)
        c->released = 1;
    else
        c = NULL;
    pthread_mutex_unlock(&clock_);
    if (c)
        client_put(c);                  /* (the open's reference: closed when the last request is done) */
}

/* ---- PRIME: buffers between clients (and processes) ----
   Export makes the kernel's own dma-buf of the object's memory (its memfd,
   or its VRAM through the gate) and gives it to the client; import asks
   the kernel which of this server's buffers a client's fd is, and makes a
   handle for that object in the importer's file. The kernel side's own
   dma-bufs are not used. Each export keeps its object (and its mapping
   here) until the kernel says the dma-buf's last descriptor closed
   (DRIHOST_BUFGONE). */
struct export {
    struct export *next;
    unsigned long long id;              /* the kernel's (DRIHOST_BUFID) */
    void *obj;                          /* the export (drm/gem_memfd.c's) */
};
static struct export *exports;
static pthread_mutex_t xlock = PTHREAD_MUTEX_INITIALIZER;

static void do_export(struct client *c, struct drihost_req *q, const void *in)
{
    struct drm_prime_handle a;
    memset(&a, 0, sizeof a);
    memcpy(&a, in, q->size < sizeof a ? q->size : sizeof a);
    void *obj, *va;
    int memfd;
    size_t len;
    int e = bsd_file_export(c->fp, a.handle, &obj, &memfd, &va, &len);
    if (e) {
        reply(q->id, -lx_errno(-e), 0, 0);  /* (the kernel side's: FreeBSD's numbers) */
        return;
    }
    struct drihost_dmabuf d = { .size = (len + 4095) & ~4095ull };
    if (memfd >= 0) {
        d.kind = DRIHOST_MAP_FILE;
        d.fd = memfd;
    } else {
        long long off;
        int fd;
        if (hc_dev_where(va, len, &fd, &off) < 0) {
            bsd_export_drop(obj);
            reply(q->id, -EINVAL, 0, 0);    /* (memory the gate does not hold: not shareable) */
            return;
        }
        d.kind = DRIHOST_MAP_VFIO;
        d.fd = fd;
        d.offset = (unsigned long long)off;
    }
    int sfd = ioctl(host, DRIHOST_DMABUF, &d);
    if (sfd < 0) {
        e = errno;
        bsd_export_drop(obj);
        reply(q->id, -e, 0, 0);
        return;
    }
    long id = ioctl(host, DRIHOST_BUFID, sfd);
    struct export *x = calloc(1, sizeof *x);
    if (id < 0 || !x) {
        close(sfd);                     /* (DRIHOST_BUFGONE comes for an id not kept: ignored) */
        bsd_export_drop(obj);
        free(x);
        reply(q->id, -EIO, 0, 0);
        return;
    }
    x->id = (unsigned long long)id, x->obj = obj;
    pthread_mutex_lock(&xlock);
    x->next = exports;
    exports = x;
    pthread_mutex_unlock(&xlock);
    struct drihost_fd g = { .id = q->id, .fd = sfd, .flags = (a.flags & DRM_CLOEXEC) ? DRIHOST_FD_CLOEXEC : 0 };
    int cfd = ioctl(host, DRIHOST_GIVEFD, &g);
    close(sfd);                         /* (the client's now; or nobody's: DRIHOST_BUFGONE comes) */
    if (cfd < 0) {
        reply(q->id, -errno, 0, 0);
        return;
    }
    a.fd = cfd;
    reply(q->id, 0, &a, sizeof a);
}

static void do_import(struct client *c, struct drihost_req *q, const void *in)
{
    struct drm_prime_handle a;
    memset(&a, 0, sizeof a);
    memcpy(&a, in, q->size < sizeof a ? q->size : sizeof a);
    struct drihost_fd t = { .id = q->id, .fd = a.fd };
    int sfd = ioctl(host, DRIHOST_TAKEFD, &t);
    if (sfd < 0) {
        reply(q->id, -errno, 0, 0);
        return;
    }
    long id = ioctl(host, DRIHOST_BUFID, sfd);
    close(sfd);
    void *obj = NULL;
    pthread_mutex_lock(&xlock);
    for (struct export *x = exports; x; x = x->next)
        if (id >= 0 && x->id == (unsigned long long)id) {
            obj = x->obj;
            break;
        }
    pthread_mutex_unlock(&xlock);
    if (!obj) {
        reply(q->id, -EINVAL, 0, 0);    /* (not one of ours: a foreign buffer, not imported yet) */
        return;
    }
    unsigned h;
    int e = bsd_file_import(c->fp, obj, &h);
    if (e) {
        reply(q->id, -lx_errno(-e), 0, 0);  /* (the kernel side's: FreeBSD's numbers) */
        return;
    }
    a.handle = h;
    reply(q->id, 0, &a, sizeof a);
}

/* The driver's other files a client gets (a DRM syncobj's: SYNCOBJ_HANDLE_TO_FD):
   each an object the kernel stands for in the client (DRIHOST_OBJECT),
   which clients pass among themselves and give back here (fd_take); the
   file kept until the kernel says its last descriptor closed
   (DRIHOST_BUFGONE). */
struct object {
    struct object *next;
    unsigned long long id;              /* the kernel's (DRIHOST_BUFID) */
    void *fp;                           /* the kernel side's file (held) */
};
static struct object *objects;

/* fp (the kernel side's) as an object: the server's fd for it, or -1 */
static int object_new(void *fp)
{
    struct drihost_dmabuf d = { .kind = DRIHOST_OBJECT, .fd = -1 };
    int sfd = ioctl(host, DRIHOST_DMABUF, &d);
    long id = sfd >= 0 ? ioctl(host, DRIHOST_BUFID, sfd) : -1;
    struct object *o = id >= 0 ? calloc(1, sizeof *o) : NULL;
    if (!o) {
        if (sfd >= 0)
            close(sfd);                 /* (DRIHOST_BUFGONE comes for an id not kept: ignored) */
        return -1;
    }
    bsd_file_hold(fp);
    o->id = (unsigned long long)id, o->fp = fp;
    pthread_mutex_lock(&xlock);
    o->next = objects;
    objects = o;
    pthread_mutex_unlock(&xlock);
    return sfd;
}

/* the object the server's sfd stands for: its file (held), or NULL */
static void *object_of(int sfd)
{
    long id = ioctl(host, DRIHOST_BUFID, sfd);
    void *fp = NULL;
    pthread_mutex_lock(&xlock);
    for (struct object *o = objects; o && id >= 0; o = o->next)
        if (o->id == (unsigned long long)id) {
            fp = o->fp;
            bsd_file_hold(fp);
            break;
        }
    pthread_mutex_unlock(&xlock);
    return fp;
}

/* a dma-buf's last descriptor closed: its export (or object) dropped */
static void do_bufgone(struct drihost_req *q)
{
    struct object *o = NULL;
    pthread_mutex_lock(&xlock);
    for (struct object **pp = &objects; *pp; pp = &(*pp)->next)
        if ((*pp)->id == q->offset) {
            o = *pp;
            *pp = o->next;
            break;
        }
    pthread_mutex_unlock(&xlock);
    if (o) {
        if (verbose)
            printf("drmhost: object %llu: its last descriptor closed, dropped\n", o->id);
        bsd_file_close(o->fp);
        free(o);
        return;
    }
    struct export *x = NULL;
    pthread_mutex_lock(&xlock);
    for (struct export **pp = &exports; *pp; pp = &(*pp)->next)
        if ((*pp)->id == q->offset) {
            x = *pp;
            *pp = x->next;
            break;
        }
    pthread_mutex_unlock(&xlock);
    if (!x)
        return;
    if (verbose)
        fprintf(stderr, "drmhost: buffer %llu: its last descriptor closed, its export dropped\n", x->id);
    bsd_export_drop(x->obj);
    free(x);
}

static void do_ioctl(struct client *c, struct drihost_req *q, const void *in)
{
    if (verbose > 2)
        fprintf(stderr, "drmhost: ioctl %#x begins\n", q->cmd);
    if (q->cmd == DRM_IOCTL_PRIME_HANDLE_TO_FD) {
        do_export(c, q, in);
        return;
    }
    if (q->cmd == DRM_IOCTL_PRIME_FD_TO_HANDLE) {
        do_import(c, q, in);
        return;
    }
    size_t len;
    int i, o;
    unsigned long cmd = bsd_cmd(q->cmd, &len, &i, &o);
    unsigned char *k = calloc(1, len ? len : 1);
    if (!k) {
        reply(q->id, -ENOMEM, 0, 0);
        return;
    }
    if (i)
        memcpy(k, in, q->size < len ? q->size : len);
    uint64_t id = q->id;
    long iarg = (long)q->arg;           /* (no argument struct: FreeBSD passes the integer by pointer) */
    uint64_t t0 = prof_every ? mono() : 0;
    int e = bsd_file_ioctl(c->fp, cmd, len ? (void *)k : (void *)&iarg, ua_client, &id);
    if (prof_every)
        __atomic_add_fetch(&prof_drv, mono() - t0, __ATOMIC_RELAXED);
    if (verbose > 1)
        fprintf(stderr, "drmhost: ioctl %#x: %d\n", q->cmd, e);
    reply(q->id, e ? -lx_errno(e) : 0, k, !e && o ? len : 0);
    free(k);
    t0 = prof_every ? mono() : 0;
    ready(c);
    if (prof_every)
        __atomic_add_fetch(&prof_ready, mono() - t0, __ATOMIC_RELAXED);
}

static void do_read(struct client *c, struct drihost_req *q)
{
    size_t n = q->len < 65536 ? q->len : 65536, got = 0;
    char *b = malloc(n ? n : 1);
    if (!b) {
        reply(q->id, -ENOMEM, 0, 0);
        return;
    }
    int e = bsd_file_read(c->fp, b, n, &got, ua_self, NULL);
    if (verbose > 1)
        fprintf(stderr, "drmhost: read %zu: %d, %zu bytes\n", n, e, got);
    reply(q->id, e ? -lx_errno(e) : (long long)got, b, e ? 0 : got);
    free(b);
    ready(c);
}

static void do_mmap(struct client *c, struct drihost_req *q)
{
    struct drihost_map m = { 0 };
    int fd;
    size_t len;
    void *va;
    if (bsd_file_memfd(c->fp, q->offset, &fd, &len) == 0) {
        m.kind = DRIHOST_MAP_FILE;
        m.fd = fd;
        m.offset = 0;
    } else if (bsd_file_vmap(c->fp, q->offset, &va, &len) == 0) {
        long long off;
        if (q->len > len || hc_dev_where(va, q->len, &fd, &off) < 0) {
            if (verbose)
                fprintf(stderr, "drmhost: mmap %#llx: the object's mapping is not the device's\n",
                        (unsigned long long)q->offset);
            reply(q->id, -EINVAL, 0, 0);
            return;
        }
        m.kind = DRIHOST_MAP_VFIO;
        m.fd = fd;
        m.offset = (uint64_t)off;
    } else {
        reply(q->id, -EINVAL, 0, 0);
        return;
    }
    if (q->len > len) {
        reply(q->id, -EINVAL, 0, 0);
        return;
    }
    reply(q->id, 0, &m, sizeof m);
}

static void *serve(void *arg)
{
    struct drihost_req *q = arg;
    if (q->op == DRIHOST_OPEN)
        do_open(q);
    else if (q->op == DRIHOST_RELEASE)
        do_release(q);
    else if (q->op == DRIHOST_BUFGONE)
        do_bufgone(q);
    else {
        struct client *c = client_get(q->client);
        if (!c)
            reply(q->id, -ENODEV, 0, 0);
        else {
            if (q->op == DRIHOST_IOCTL)
                do_ioctl(c, q, q + 1);
            else if (q->op == DRIHOST_READ)
                do_read(c, q);
            else if (q->op == DRIHOST_MMAP)
                do_mmap(c, q);
            else
                reply(q->id, -EINVAL, 0, 0);
            client_put(c);
        }
    }
    free(q);
    return 0;
}

/* ---- the workers ----
   Each request is served on a thread of its own (a driver's ioctl may
   sleep: a fence wait, a lock; the others go on meanwhile). The threads
   are kept, not made per request (a thread's making, its stack's mapping
   and unmapping cost far more than most ioctls: 0087). Idle workers all
   wait in read, side by side (the kernel wakes one for each request: no
   lock of ours to take turns at, no futex calls); the one that takes a
   request, if no other is left reading, starts one first. A worker done serving goes back to
   reading, unless IDLE_MAX others already are (then it ends). */
#define IDLE_MAX 4
/* at most this many workers in all: requests past them wait in the kernel's
   queue. A request that blocks for good (a lock never let go) whose client
   gives up and asks again (libdrm's drmIoctl retries on EINTR: Xorg's timer
   signals) would otherwise start a thread each time, until the system's
   process table was full (0087: xrandr on the NUC, 4096 threads) */
#define WORKERS_MAX 64
static int workers = 1;                 /* (atomics; main's worker counted) */
static int readers;                     /* (workers reading, or waiting to: atomics) */
static pthread_attr_t wattr;

static void *worker(void *keep)
{
    size_t bufsz = sizeof(struct drihost_req) + 65536;
    for (;;) {
        struct drihost_req *q = malloc(bufsz);
        if (!q) {
            printf("drmhost: no memory for a request\n");
            exit(1);
        }
        ssize_t r;
        uint64_t t1 = prof_every ? mono() : 0;
        do
            r = read(host, q, bufsz);   /* (each reader its own request: the kernel wakes one) */
        while (r < 0 && errno == EINTR);
        if (prof_every) {
            uint64_t t2 = mono();
            __atomic_add_fetch(&prof_read, t2 - t1, __ATOMIC_RELAXED);
            prof_t = t2;
        }
        if (r < (ssize_t)sizeof *q) {
            printf("drmhost: read /dev/dri-host: %s\n", r < 0 ? strerror(errno) : "short");
            exit(1);
        }
        if (__atomic_sub_fetch(&readers, 1, __ATOMIC_SEQ_CST) == 0) {
            if (__atomic_add_fetch(&workers, 1, __ATOMIC_SEQ_CST) > WORKERS_MAX) {
                __atomic_sub_fetch(&workers, 1, __ATOMIC_SEQ_CST);
                static int said;
                if (!said++)
                    printf("drmhost: %d workers busy: more requests wait for one (a request stuck in the driver?)\n",
                           WORKERS_MAX);
            } else {
                pthread_t t;
                __atomic_add_fetch(&readers, 1, __ATOMIC_SEQ_CST);
                if (pthread_create(&t, &wattr, worker, NULL)) {
                    __atomic_sub_fetch(&readers, 1, __ATOMIC_SEQ_CST);  /* (none: this one reads again when done) */
                    __atomic_sub_fetch(&workers, 1, __ATOMIC_SEQ_CST);
                }
            }
        }
        serve(q);
        if (prof_every) {
            uint64_t n = __atomic_add_fetch(&prof_n, 1, __ATOMIC_RELAXED);
            if (n % (uint64_t)prof_every == 0) {
                fprintf(stderr, "drmhost: prof %llu requests: read (blocked) %llu, to the reply %llu (driver %llu; client accesses %llu each, %llu ns all), reply %llu, ready %llu ns each\n",
                        (unsigned long long)n, (unsigned long long)(prof_read / n),
                        (unsigned long long)(prof_work / n), (unsigned long long)(prof_drv / n),
                        (unsigned long long)(prof_uan * 100 / n), (unsigned long long)(prof_ua / n),
                        (unsigned long long)(prof_reply / n), (unsigned long long)(prof_ready / n));
                prof_n = prof_read = prof_work = prof_reply = prof_ua = prof_uan = prof_drv = prof_ready = 0;
            }
        }
        if (!keep && __atomic_load_n(&readers, __ATOMIC_SEQ_CST) >= IDLE_MAX) {
            __atomic_sub_fetch(&workers, 1, __ATOMIC_SEQ_CST);
            return 0;
        }
        __atomic_add_fetch(&readers, 1, __ATOMIC_SEQ_CST);
    }
}

/* events arrive from the driver's side (a vblank, a flip done): DRM wakes
   its readers (selwakeup, through LinuxKPI's poll wakeup), and that wakes
   the poller, which looks at the clients' poll state again (a second at
   the most between looks, in case a wakeup came another way) */
static pthread_mutex_t wake_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake_cond = PTHREAD_COND_INITIALIZER;
static int woken;

static void selhook(void)
{
    pthread_mutex_lock(&wake_lock);     /* (short: DRM may hold its event lock here) */
    woken = 1;
    pthread_cond_signal(&wake_cond);
    pthread_mutex_unlock(&wake_lock);
}

static void *poller(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&wake_lock);
        if (!woken) {
            struct timespec t;
            clock_gettime(CLOCK_REALTIME, &t);
            t.tv_sec += 1;
            pthread_cond_timedwait(&wake_cond, &wake_lock, &t);
        }
        woken = 0;
        pthread_mutex_unlock(&wake_lock);
        struct client *some[64];
        int n = 0;
        pthread_mutex_lock(&clock_);
        for (struct client *c = clients; c && n < 64; c = c->next)
            if (!c->released) {
                c->refs++;
                some[n++] = c;
            }
        pthread_mutex_unlock(&clock_);
        for (int i = 0; i < n; i++) {
            ready(some[i]);
            client_put(some[i]);
        }
    }
    return 0;
}

/* ---- descriptors in a client's ioctl (kern/file.c's hooks; ctx: the
   request's id) ---- */

static int fd_reserve(void *ctx, int cloexec)
{
    struct drihost_fd r = { .id = *(uint64_t *)ctx, .fd = -1, .flags = cloexec ? DRIHOST_FD_CLOEXEC : 0 };
    int n = ioctl(host, DRIHOST_RESERVEFD, &r);
    return n < 0 ? -errno : n;
}

static void fd_unreserve(void *ctx, int n)
{
    struct drihost_installfd i = { .id = *(uint64_t *)ctx, .fd = -1, .target = n };
    ioctl(host, DRIHOST_INSTALLFD, &i);
}

/* the driver's fence done: the kernel's, the client's, signaled */
static void fence_done(void *arg, int status)
{
    int sfd = (int)(intptr_t)arg;
    struct drihost_signal s = { .fd = sfd, .status = status < 0 ? -lx_errno(-status) : 0 };
    if (ioctl(host, DRIHOST_SIGNAL, &s) < 0)
        printf("drmhost: signal a fence: %s\n", strerror(errno));
    close(sfd);
}

/* a file the driver gave the client (fd_install): a fence becomes a
   kernel fence; anything else (a syncobj's file) an object */
static void fd_fill(void *ctx, int n, void *fp)
{
    void *fence = fp ? bsd_file_fence(fp) : NULL;
    int sfd = fence ? ioctl(host, DRIHOST_FENCE, 0) : fp ? object_new(fp) : -1;
    struct drihost_installfd i = { .id = *(uint64_t *)ctx, .fd = sfd, .target = n };
    if (ioctl(host, DRIHOST_INSTALLFD, &i) < 0 || (fp && sfd < 0))
        printf("drmhost: the client's descriptor %d not filled: %s\n", n, strerror(errno));
    if (!fence && sfd >= 0)
        close(sfd);                     /* (the client's now; or nobody's: DRIHOST_BUFGONE comes) */
    if (fence && sfd >= 0)
        bsd_fence_notify(fence, fence_done, (void *)(intptr_t)sfd);
    else if (fence)
        bsd_fence_notify(fence, fence_done, (void *)(intptr_t)-1);
}

/* a client's fence, waited for: the stand-in signaled with it */
struct waiter {
    int sfd;
    void *fence;
};

static int fence_info(int fd)
{
    struct sync_file_info in;
    memset(&in, 0, sizeof in);
    return ioctl(fd, SYNC_IOC_FILE_INFO, &in) < 0 ? -9999 : in.status;
}

static void *wait_fence(void *arg)
{
    struct waiter *w = arg;
    struct pollfd p = { .fd = w->sfd, .events = POLLIN };
    while (poll(&p, 1, -1) < 0 && errno == EINTR)
        ;
    int st = fence_info(w->sfd);
    bsd_fence_signal(w->fence, st == 1 ? 0 : -5);      /* (EIO: the driver's side's errno, the same) */
    close(w->sfd);
    free(w);
    return 0;
}

static void *fd_take(void *ctx, int n)
{
    struct drihost_fd t = { .id = *(uint64_t *)ctx, .fd = n };
    int sfd = ioctl(host, DRIHOST_TAKEFD, &t);
    if (sfd < 0)
        return NULL;
    int st = fence_info(sfd);           /* (a fence; or an object of ours; a dma-buf comes by PRIME) */
    if (st == -9999) {
        void *fp = object_of(sfd);
        close(sfd);
        return fp;
    }
    int kfd;
    void *fence;
    struct waiter *w = malloc(sizeof *w);
    if (!w || bsd_fence_stand_in(&kfd, &fence)) {
        close(sfd);
        free(w);
        return NULL;
    }
    void *fp = bsd_fd_take(kfd);
    w->sfd = sfd, w->fence = fence;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 128 << 10);
    pthread_t th;
    if (st != 0 || pthread_create(&th, &at, wait_fence, w))
        wait_fence(w);                  /* (signaled already; or no thread: waited for here) */
    pthread_attr_destroy(&at);
    return fp;
}

static const struct bsd_fdhooks fdhooks = { fd_reserve, fd_fill, fd_unreserve, fd_take };

static void names(void *arg, const char *name)
{
    (void)arg;
    if (!card[0] && strncmp(name, "dri/card", 8) == 0)
        snprintf(card, sizeof card, "%s", name);
    if (!render[0] && strncmp(name, "dri/renderD", 11) == 0)
        snprintf(render, sizeof render, "%s", name);
}

static void crashed(int sig)
{
    void *pc[48];
    int n = backtrace(pc, 48);
    dprintf(2, "drmhost: signal %d, backtrace:\n", sig);
    for (int i = 0; i < n; i++)
        dprintf(2, "drmhost:   %p\n", pc[i]);
    signal(sig, SIG_DFL);
    raise(sig);
}

int bsd_console_mem(int *fd, unsigned *w, unsigned *h, unsigned *pitch, unsigned *bpp);
void bsd_console_flush(void);

/* the console buffer in memory (a shmem-helper driver's fbdev: a memfd),
   which the kernel maps and draws on; shown when the kernel says it drew,
   looked at 25 times a second (the driver copies it to the screen) */
static void *console_flusher(void *arg)
{
    (void)arg;
    for (;;) {
        usleep(40000);
        if (ioctl(host, DRIHOST_DRAWN) > 0)
            bsd_console_flush();
    }
    return NULL;
}

static void console_mem(void)
{
    int fd;
    unsigned w, h, p, b;
    if (bsd_console_mem(&fd, &w, &h, &p, &b) < 0) {
        printf("drmhost: no console buffer (the driver has no fbdev)\n");
        return;
    }
    bsd_console_show();
    struct drihost_console con = { .fd = fd, .width = w, .height = h, .pitch = p, .bpp = b, .offset = 0 };
    if (ioctl(host, DRIHOST_CONSOLE, &con) < 0) {
        printf("drmhost: DRIHOST_CONSOLE (memory): %s\n", strerror(errno));
        return;
    }
    pthread_t t;
    pthread_create(&t, NULL, console_flusher, NULL);
    pthread_detach(t);
    bsd_console_flush();
    printf("drmhost: the console on the driver's buffer, %ux%u (in memory)\n", w, h);
}

void bsd_pci_ids(void (*fn)(const char *drv, unsigned v, unsigned d, unsigned sv, unsigned sd, unsigned cls,
                            unsigned mask));

/* --ids: one line per table entry, "vendor device subvendor subdevice
   class mask driver" in hex (ffff: any), for rainyday-gpud */
static void print_id(const char *drv, unsigned v, unsigned d, unsigned sv, unsigned sd, unsigned cls,
                     unsigned mask)
{
    printf("%04x %04x %04x %04x %06x %06x %s\n", v & 0xffff, d & 0xffff, sv & 0xffff, sd & 0xffff, cls, mask, drv);
}

/* GPU_VIDEO="CONNECTOR:MODE ..." (rainyday-gpud: the kernel command line's
   video= options, Linux's form, e.g. DP-1:1920x1080@60e, the e forcing the
   connector on with no screen there to say so): drm-kmod reads each as its
   tunable kern.vt.fb.modes.CONNECTOR (drivers/video/cmdline.c), set here
   before the driver attaches and looks at its connectors. One with no
   connector named (video=1024x768): kern.vt.fb.default_mode. */
int kern_setenv(const char *name, const char *value);
static void video_options(void)
{
    const char *v = getenv("GPU_VIDEO");
    if (!v)
        return;
    char *all = strdup(v), *save = 0;
    for (char *o = all ? strtok_r(all, " ", &save) : 0; o; o = strtok_r(0, " ", &save)) {
        char name[96];
        char *colon = strchr(o, ':');
        if (colon && colon - o < 48) {
            snprintf(name, sizeof name, "kern.vt.fb.modes.%.*s", (int)(colon - o), o);
            o = colon + 1;
        } else
            snprintf(name, sizeof name, "kern.vt.fb.default_mode");
        if (*o && kern_setenv(name, o) == 0)
            printf("drmhost: video: %s=%s\n", name, o);
    }
    free(all);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    if (argc > 1 && strcmp(argv[1], "--ids") == 0) {
        bsd_init();
        bsd_pci_ids(print_id);
        return 0;
    }
    signal(SIGABRT, crashed);
    signal(SIGSEGV, crashed);
    signal(SIGPIPE, SIG_IGN);
    verbose = getenv("GPU_VERBOSE") ? atoi(getenv("GPU_VERBOSE")) : 0;
    prof_every = getenv("DRMHOST_PROF") ? atol(getenv("DRMHOST_PROF")) : 0;
    if (verbose < 1 && getenv("GPU_VERBOSE"))
        verbose = 1;
    int n = getenv("DRM_CARD") ? atoi(getenv("DRM_CARD")) : 0;
    /* the device first: what the drivers' module loads (bsd_init's
       SYSINITs) take from it is known by then (i915: its stolen memory,
       host/istolen.c; it copies the base and size at load). A failure is
       bsd_pci_attach's to report. */
    struct rlimit nofile;               /* (a memfd per anonymous object, kern/vm.c: as many descriptors as allowed) */
    if (getrlimit(RLIMIT_NOFILE, &nofile) == 0 && nofile.rlim_cur < nofile.rlim_max) {
        nofile.rlim_cur = nofile.rlim_max;
        setrlimit(RLIMIT_NOFILE, &nofile);
    }
    extern unsigned long __drm_debug;   /* (DRM_DEBUG=mask: drm's debug categories, as Linux's drm.debug) */
    if (getenv("DRM_DEBUG"))
        __drm_debug = strtoul(getenv("DRM_DEBUG"), 0, 0);
    const char *early = "?";
    hc_pci_open(&early);
    bsd_init();
    video_options();
    const char *why = "?";
    int e = bsd_pci_attach(&why);
    if (e) {
        printf("drmhost: no device: %s (%d)\n", why, e);
        return 1;
    }
    bsd_dev_names("", names, NULL);
    if (!card[0]) {
        printf("drmhost: no dri/card: the driver did not attach\n");
        return 1;
    }
    if ((host = open("/dev/dri-host", O_RDWR | O_CLOEXEC)) < 0) {
        printf("drmhost: /dev/dri-host: %s\n", strerror(errno));
        return 1;
    }
    int dfd = hc_pci_devfd();
    if (dfd >= 0 && ioctl(host, DRIHOST_DEVICE, dfd) < 0)
        printf("drmhost: DRIHOST_DEVICE: %s (the card's sysfs place unnamed)\n", strerror(errno));
    if (ioctl(host, DRIHOST_REGISTER, n) < 0) {
        printf("drmhost: register card%d: %s\n", n, strerror(errno));
        return 1;
    }
    printf("drmhost: %s served as /dev/dri/card%d%s%s\n", card, n, render[0] ? ", and " : "",
           render[0] ? "the render node" : "");
    /* the kernel's console on the driver's fbdev buffer (what the card
       shows while no client sets a mode; DRM goes back to it when the last
       client closes) */
    unsigned long long cpa;
    unsigned cw, ch, cp, cb;
    int cfd;
    long long coff;
    if (getenv("DRM_NOCONSOLE"))
        ;
    else if (bsd_console_fb(&cpa, &cw, &ch, &cp, &cb) < 0)
        console_mem();
    else if (hc_dev_region_wc(cpa, (size_t)cp * ch, &cfd, &coff) < 0)
        printf("drmhost: the console buffer (%#llx) is not in the card's VRAM: no console there\n", cpa);
    else {
        bsd_console_show();
        struct drihost_console con = { .fd = cfd, .width = cw, .height = ch, .pitch = cp, .bpp = cb,
                                       .offset = (unsigned long long)coff };
        if (ioctl(host, DRIHOST_CONSOLE, &con) < 0)
            printf("drmhost: DRIHOST_CONSOLE: %s\n", strerror(errno));
        else
{
            printf("drmhost: the console on the driver's buffer, %ux%u\n", cw, ch);
            /* (the kernel's text there: lit pixels, looked at through the
               driver's own mapping) */
            volatile uint32_t *px = bsd_console_va();
            if (px && getenv("DRM_CONSOLE_CHECK")) {
                usleep(500000);
                unsigned long lit = 0;
                for (unsigned y = 0; y < ch; y++)
                    for (unsigned x = 0; x < cw; x++)
                        lit += (px[(size_t)y * (cp / 4) + x] & 0xffffff) != 0;
                printf("drmhost: console check: %lu pixels lit\n", lit);
            }
        }
    }
    /* the card held, the node registered: the rest as an ordinary user
       (DRM_UID, DRM_GID: rainyday-gpud's drv-gpu), as usbhid and rumpnic
       do. What it opens later is firmware (/lib/firmware, readable). */
    if (getenv("DRM_UID")) {
        uid_t u = (uid_t)atoi(getenv("DRM_UID"));
        gid_t g = getenv("DRM_GID") ? (gid_t)atoi(getenv("DRM_GID")) : (gid_t)u;
        if (setgroups(0, 0) < 0 || setresgid(g, g, g) < 0 || setresuid(u, u, u) < 0) {
            printf("drmhost: cannot become uid %u: %s\n", (unsigned)u, strerror(errno));
            return 1;
        }
        printf("drmhost: running as uid %u\n", (unsigned)u);
    }
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 256 << 10);
    pthread_t t;
    bsd_set_selhook(selhook);
    bsd_set_fdhooks(&fdhooks);
    pthread_create(&t, &at, poller, NULL);
    wattr = at;
    readers = 1;
    worker((void *)1);                  /* (this thread: a worker that stays) */
    return 1;
}

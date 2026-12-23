/* Rainyday: DRM devices served by a process (the unit CONFIG_DRI; ticket
   0064, docs/gpu.md). A GPU driver runs in user space: it gets its card
   through the device gate (VFIO) and serves /dev/dri/cardN and
   /dev/dri/renderD(128+N) through /dev/dri-host (include/uapi/rainyday/
   drihost.h has the interface). Each client call becomes a request the
   server reads and answers; the client sleeps until then.

   What the server can reach of a client:
   - an ioctl's fixed-size argument, copied in and out by the kernel (the
     size and direction in the command number);
   - the client's memory, through DRIHOST_ACCESS, only while that client's
     ioctl is open (read and not yet answered): the pointers inside DRM's
     arguments. Never at any other time;
   - a mapping: the client's mmap asks the server, whose answer names
     memory the server holds itself (a regular file it has open, a memfd;
     or a region of a device gated to it). The kernel checks that against
     the server's own descriptors and maps those pages into the client.
     The server never names a physical address.

   Under the big kernel lock, like the rest; a sleep (a client waiting for
   its answer, the server for a request) gives it up, so every state is
   looked at again after one. */
#include <stdint.h>
#include <linux/types.h>
#include <rainyday/drihost.h>           /* (include/uapi: shared with the servers) */
#include "dri.h"
#include "vfio.h"
#include "usbfs.h"
#include "pci.h"
#include "fb.h"
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../mm.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "../console.h"

#ifndef O_ACCMODE
#define O_ACCMODE 3                     /* (syscall.c's) */
#define O_RDWR    2
#endif
#define NHOST     64                    /* cardN: N below this */
#define MAXIOC    16383                 /* an ioctl's argument: IOC_SIZE's most */
#define MAXREAD   65536                 /* a read's most (DRM's events are small) */
#define MAXRES    8                     /* numbers one ioctl may have promised at once */
#define MAXACCESS (64u << 20)           /* one DRIHOST_ACCESS's most */

#define Q_QUEUED  0                     /* not yet read by the server */
#define Q_OPEN    1                     /* read, not yet answered */
#define Q_DONE    2                     /* answered (or failed): the client takes it */

struct dri_req {
    struct dri_req *next;
    struct drihost_req r;
    void *in;                           /* r.size bytes the server reads after r */
    int state;
    int nowait;                         /* a release: nobody waits; freed once read */
    int abandoned;                      /* its client stopped waiting (a signal): freed when answered */
    struct proc *caller;                /* while open: whose memory DRIHOST_ACCESS reaches */
    struct mm *mm;
    long result;
    void *out;                          /* the reply's data (an ioctl's out-part, a read's bytes) */
    uint32_t outsize;
    struct file *mapf;                  /* mmap: the server's file (held), or 0 */
    uint64_t mappa;                     /* mmap of a gated device: the address */
    struct file *mapdev;                /* and the device's file (held: the mapping holds it) */
    int mapwc;                          /* its WC alias (only a prefetchable BAR has one) */
    struct drihost_map map;
    struct fdtable *rfdt;               /* DRIHOST_RESERVEFD's: the caller's table (held) */
    int nres;
    int res[MAXRES];                    /* the numbers promised, not yet filled */
    uint8_t rcloexec[MAXRES];
};

struct dri_client {
    struct dri_client *next;
    struct dri_host *h;
    uint64_t id;
    uint32_t minor;
    uint32_t events;                    /* DRIHOST_READY's */
};

struct dri_host {
    int refs;                           /* its file, and each client */
    int n;                              /* cardN (videoN, sound card N); -1: not registered */
    int kind;                           /* DRIHOST_KIND_* */
    int admin;                          /* opened with CAP_SYS_ADMIN (or made through one that was) */
    int dead;                           /* its file closed: everything fails ENODEV */
    uint64_t next_id;
    struct dri_req *queue, **qtail;
    struct dri_req *open;
    struct dri_client *clients;
    char slot[16];                      /* DRIHOST_DEVICE's PCI function ("0000:01:00.0"), or "" */
    struct sysfs_usbif usb;             /* DRIHOST_USBDEVICE's interface (idx -1: none) */
    uint64_t console;                   /* DRIHOST_CONSOLE's buffer (its address), or 0 */
    void *con_va;                       /* a buffer in memory: mapped here (con_pages pages) */
    uint64_t con_pages;
};

#define NKIND 3                         /* DRIHOST_KIND_DRM, _VIDEO, _SOUND */
#define NSOUND 8                        /* sound cards: N*32+31 fits a minor's 8 bits */
static struct dri_host *hosts_of[NKIND][NHOST];
#define hosts (hosts_of[DRIHOST_KIND_DRM])
static void kind_nodes(struct dri_host *h, int make);
static uint64_t next_client = 1;

static void host_put(struct dri_host *h)
{
    if (--h->refs == 0)
        kfree(h);
}

/* numbers promised and never filled: free again (the request answered:
   no more come) */
static void unreserve_all(struct dri_req *q)
{
    for (int i = 0; i < q->nres; i++)
        q->rfdt->reserved[q->res[i]] = 0;
    q->nres = 0;
    if (q->rfdt) {
        fdt_put(q->rfdt);
        q->rfdt = 0;
    }
}

static void req_free(struct dri_req *q)
{
    unreserve_all(q);
    if (q->mm)
        mm_drop(q->mm);
    if (q->mapf)
        file_put(q->mapf);
    if (q->mapdev)
        file_put(q->mapdev);
    kfree(q->in);
    kfree(q->out);
    kfree(q);
}

/* ---- the client's side ------------------------------------------------ */

static struct dri_req *req_new(struct dri_client *c, uint32_t op, uint32_t insize)
{
    struct dri_req *q = kzalloc(sizeof *q);
    if (!q)
        return 0;
    if (insize && !(q->in = kmalloc(insize))) {
        kfree(q);
        return 0;
    }
    q->r.client = c->id;
    q->r.op = op;
    q->r.size = insize;
    q->r.minor = c->minor;
    q->r.pid = current ? current->tgid : 0;
    q->r.uid = current ? (int32_t)current->uid : 0;
    return q;
}

static void enqueue(struct dri_host *h, struct dri_req *q)
{
    q->r.id = ++h->next_id;
    q->state = Q_QUEUED;
    q->next = 0;
    *h->qtail = q;
    h->qtail = &q->next;
    wakeup_one(h);                      /* (one reader: each takes one request; 0087) */
    poll_wake_key(h);                   /* (the server's own pollers, not the system's) */
}

static void unqueue(struct dri_host *h, struct dri_req *q)
{
    for (struct dri_req **pp = &h->queue; *pp; pp = &(*pp)->next)
        if (*pp == q) {
            *pp = q->next;
            if (h->qtail == &q->next)
                h->qtail = pp;
            return;
        }
}

/* send q and wait for its answer; its result (q is the caller's to free
   unless it returns -EINTR with q left to the server). A signal ends the
   wait only while q is queued (the server never saw it: asked again, it
   is asked once); once taken, only SIGKILL does, as a Linux ioctl runs to
   its end in the caller. (An X server's GETCONNECTOR, its signals and
   libdrm's asking again on EINTR queued the same probe 63 times, each
   abandoned one still run: xrandr waited minutes; 0087.) */
static long call(struct dri_client *c, struct dri_req *q, int *kept)
{
    struct dri_host *h = c->h;
    *kept = 0;
    if (h->dead)
        return -ENODEV;
    q->caller = current;
    q->mm = q->r.op == DRIHOST_IOCTL ? mm_hold(current) : 0;
    enqueue(h, q);
    while (q->state != Q_DONE) {
        int r = q->state == Q_QUEUED ? sleep_on(q) : sleep_killable(q);
        if (r < 0 && q->state != Q_DONE) {
            if (q->state == Q_QUEUED) {
                unqueue(h, q);          /* (the server never saw it) */
            } else if (!(current->sig_pending & SIGBIT(SIGKILL))) {
                continue;               /* (taken meanwhile: waited for, killable) */
            } else {
                q->abandoned = 1;       /* its answer frees it; no more access to us */
                q->caller = 0;
                if (q->mm) {
                    mm_drop(q->mm);
                    q->mm = 0;
                }
                *kept = 1;
            }
            return -EINTR;
        }
    }
    return q->result;
}

static struct dri_client *client_of(struct file *f)
{
    return f->priv;
}

int dri_open(uint32_t rdev, struct file **out, int flags)
{
    uint32_t minor = rdev & 0xFF;      /* (DEV(226, minor): fs.h's DEV keeps 8 bits here) */
    uint32_t major = rdev >> 8, kind = DRIHOST_KIND_DRM;
    uint32_t n = minor >= 128 ? minor - 128 : minor;
    if (major == VIDEO_MAJOR) {
        kind = DRIHOST_KIND_VIDEO;
        n = minor;
    } else if (major == SOUND_MAJOR) {
        uint32_t sub = minor % 32;      /* (control 0, playback 16, capture 24: what make_nodes made) */
        kind = DRIHOST_KIND_SOUND;
        n = minor / 32;
        if (sub != 0 && sub != 16 && sub != 24)
            return -ENXIO;
    }
    if (n >= NHOST || !hosts_of[kind][n] || hosts_of[kind][n]->dead)
        return -ENXIO;
    struct dri_host *h = hosts_of[kind][n];
    struct dri_client *c = kzalloc(sizeof *c);
    struct file *f = c ? file_new(FILE_DRI, flags) : 0;
    if (!f) {
        kfree(c);
        return -ENOMEM;
    }
    c->h = h;
    c->id = next_client++;
    c->minor = minor;
    h->refs++;
    c->next = h->clients;
    h->clients = c;
    f->priv = c;
    struct dri_req *q = req_new(c, DRIHOST_OPEN, 0);
    long r = -ENOMEM;
    int kept = 0;
    if (q) {
        q->r.flags = (uint32_t)flags;
        r = call(c, q, &kept);
        if (!kept)
            req_free(q);
    }
    if (r < 0) {
        f->priv = 0;                    /* (dri_close: nothing to tell the server) */
        file_put(f);
        for (struct dri_client **pp = &h->clients; *pp; pp = &(*pp)->next)
            if (*pp == c) {
                *pp = c->next;
                break;
            }
        kfree(c);
        host_put(h);
        return (int)r;
    }
    *out = f;
    return 0;
}

void dri_close(struct file *f)
{
    struct dri_client *c = client_of(f);
    if (!c)
        return;
    struct dri_host *h = c->h;
    for (struct dri_client **pp = &h->clients; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    if (!h->dead) {                     /* told, not waited for */
        struct dri_req *q = req_new(c, DRIHOST_RELEASE, 0);
        if (q) {
            q->nowait = 1;
            enqueue(h, q);
        }
    }
    kfree(c);
    host_put(h);
}

#define IOC_DIR(r)  ((uint32_t)(r) >> 30)
#define IOC_SIZE(r) (((uint32_t)(r) >> 16) & 0x3FFF)

/* req: as the kernel numbers it (its direction and size); cmd: as the program did */
long dri_ioctl(struct file *f, uint64_t req, uint32_t cmd, unsigned long arg)
{
    struct dri_client *c = client_of(f);
    uint32_t dir = IOC_DIR(req), size = IOC_SIZE(req);
    if (c->h->dead)
        return -ENODEV;
    struct dri_req *q = req_new(c, DRIHOST_IOCTL, (dir & 1) ? size : 0);
    if (!q)
        return -ENOMEM;
    q->r.cmd = cmd;
    q->r.arg = arg;
    q->r.flags = (uint32_t)f->flags;    /* (O_NONBLOCK now: fcntl may have changed it since open) */
    if ((dir & 1) && size && copy_from_user(q->in, arg, size)) {
        req_free(q);
        return -EFAULT;
    }
    int kept;
    long r = call(c, q, &kept);
    if (kept)
        return r;
    if (r >= 0 && (dir & 2) && q->outsize) {
        uint32_t n = q->outsize < size ? q->outsize : size;
        if (copy_to_user(arg, q->out, n))
            r = -EFAULT;
    }
    req_free(q);
    return r;
}

long dri_read(struct file *f, void *buf, uint64_t n)
{
    struct dri_client *c = client_of(f);
    if (c->h->dead)
        return -ENODEV;
    if ((f->flags & O_NONBLOCK) && !(c->events & POLLIN))
        return -EAGAIN;
    struct dri_req *q = req_new(c, DRIHOST_READ, 0);
    if (!q)
        return -ENOMEM;
    q->r.len = n < MAXREAD ? n : MAXREAD;
    int kept;
    long r = call(c, q, &kept);
    if (kept)
        return r;
    if (r >= 0) {
        r = q->outsize < q->r.len ? (long)q->outsize : (long)q->r.len;
        memcpy(buf, q->out, (uint64_t)r);
    }
    req_free(q);
    return r;
}

int dri_poll(struct file *f)
{
    struct dri_client *c = client_of(f);
    poll_key(c);                        /* (woken by its own events: DRIHOST_READY) */
    if (c->h->dead)
        return POLLERR | POLLHUP;
    if (c->h->kind == DRIHOST_KIND_SOUND)   /* (a PCM's: room to write is the server's to say, and an xrun) */
        return (int)(c->events & (POLLIN | POLLOUT | POLLERR | POLLPRI));
    return (int)(c->events & POLLIN) | POLLOUT;
}

/* the client's mmap: the server says what backs [off, off + len); *mapf
   (held: the caller drops it) and *foff, or *pa and *wc */
long dri_mmap(struct file *f, uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff,
              uint64_t *pa, int *wc, struct file **devf)
{
    struct dri_client *c = client_of(f);
    *mapf = 0;
    *pa = 0;
    *devf = 0;
    if (c->h->dead)
        return -ENODEV;
    struct dri_req *q = req_new(c, DRIHOST_MMAP, 0);
    if (!q)
        return -ENOMEM;
    q->r.offset = off;
    q->r.len = len;
    q->r.flags = (uint32_t)prot;
    int kept;
    long r = call(c, q, &kept);
    if (kept)
        return r;
    if (r >= 0) {
        if (q->mapf) {
            *mapf = q->mapf;            /* (the reference passes to the caller) */
            q->mapf = 0;
            *foff = q->map.offset;
        } else {
            *pa = q->mappa;
            *wc = q->mapwc;
            *devf = q->mapdev;          /* (the reference passes to the caller) */
            q->mapdev = 0;
        }
    }
    req_free(q);
    return r < 0 ? r : 0;
}

/* ---- the server's side ------------------------------------------------ */

int drihost_open(struct file **out, int flags)
{
    struct dri_host *h = kzalloc(sizeof *h);
    struct file *f = h ? file_new(FILE_DRIHOST, flags) : 0;
    if (!f) {
        kfree(h);
        return -ENOMEM;
    }
    h->refs = 1;
    h->n = -1;
    h->usb.idx = -1;
    h->qtail = &h->queue;
    h->admin = capable(CAP_SYS_ADMIN);
    f->priv = h;
    *out = f;
    return 0;
}

static void fail(struct dri_req *q)
{
    if (q->nowait || q->abandoned) {
        req_free(q);
        return;
    }
    q->result = -ENODEV;
    q->state = Q_DONE;
    wakeup(q);
}

/* DRIHOST_CONSOLE on a buffer in memory: [offset, + pitch * height) of
   the server's memfd (a driver whose console buffer is system memory,
   shown by the driver when told it changed: DRIHOST_DRAWN). Its pages
   mapped here, each held; a mapping given up stays until the next one is
   made (a CPU may still be drawing through it as its driver goes). */
static struct { void *va; uint64_t pages; } con_old;

/* /dev/fb0, made when a driver's buffer is the first framebuffer this boot
   (no loader's screen: as Linux's fbdev emulation registers fb0); kept,
   refusing opens (ENXIO) while there is none */
static void fb_node(void)
{
    fs_mknod(fs_ipath(mount_devroot()), "fb0", S_IFCHR | 0660, DEV_FB0);   /* (EEXIST: there) */
}

static long console_mem(struct dri_host *h, struct file *g, const struct drihost_console *c)
{
    uint64_t len = (uint64_t)c->pitch * c->height;
    if (!g->inode || !g->inode->memfd || (c->offset & (PAGE_SIZE - 1)) ||
        c->offset > g->inode->size || len > g->inode->size - c->offset)     /* (never a sum that wraps: 0163) */
        return -EINVAL;
    if ((g->flags & O_ACCMODE) != O_RDWR || (g->inode->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)))
        return -EACCES;                 /* (the console writes it: not a sealed memfd, nor a client's
                                           pages lent read-only, the second audit) */
    if (h->console)
        return -EBUSY;
    uint64_t n = PAGE_ROUND_UP(len) / PAGE_SIZE;
    uint64_t *pa = kmalloc(n * sizeof *pa);
    if (!pa)
        return -ENOMEM;
    for (uint64_t i = 0; i < n; i++)
        if (fs_page(g->inode, c->offset / PAGE_SIZE + i, &pa[i], 1) < 0 || !pa[i]) {
            kfree(pa);
            return -ENOMEM;
        }
    if (con_old.va) {
        kpages_free(con_old.va, con_old.pages);
        con_old.va = 0;
    }
    void *va = kpages_map(pa, n);
    uint64_t id = pa[0];
    kfree(pa);
    if (!va)
        return -ENOMEM;
    if (screen_attach_va(va, id, c->width, c->height, c->pitch, c->bpp) < 0) {
        kpages_free(va, n);
        return -EBUSY;
    }
    h->console = id;
    h->con_va = va;
    h->con_pages = n;
    fb_driver_attach(0, g, c->offset, va, c->width, c->height, c->pitch);   /* (/dev/fb0: that buffer) */
    fb_node();
    screen_drawn();                     /* (the server shows it first anyway) */
    return 0;
}

static void make_nodes(int n, int make);

void drihost_close(struct file *f)
{
    struct dri_host *h = f->priv;
    h->dead = 1;
    if (h->console) {
        screen_detach(h->console);      /* (its driver goes: the console with it) */
        fb_driver_detach();             /* (and /dev/fb0: the firmware's again, once the card is back) */
    }
    if (h->con_va) {                    /* (its pages: freed with the next one's) */
        if (con_old.va)
            kpages_free(con_old.va, con_old.pages);
        con_old.va = h->con_va;
        con_old.pages = h->con_pages;
        h->con_va = 0;
    }
    if (h->n >= 0 && h->kind != DRIHOST_KIND_DRM && hosts_of[h->kind][h->n] == h) {
        hosts_of[h->kind][h->n] = 0;
        kind_nodes(h, 0);               /* (its device is gone: so are they) */
    } else if (h->n >= 0 && hosts[h->n] == h) {
        hosts[h->n] = 0;
        make_nodes(h->n, 0);
        sysfs_drm_remove((uint32_t)h->n, h->slot[0] ? h->slot : 0);
        sysfs_drm_remove(128u + (uint32_t)h->n, h->slot[0] ? h->slot : 0);
    }
    while (h->queue) {
        struct dri_req *q = h->queue;
        h->queue = q->next;
        fail(q);
    }
    h->qtail = &h->queue;
    while (h->open) {
        struct dri_req *q = h->open;
        h->open = q->next;
        fail(q);
    }
    dribuf_owner_gone(h);               /* (its fences never signaled: failed) */
    wakeup(&poll_chan);                 /* (its clients' poll: POLLHUP) */
    host_put(h);
}

/* one of the server's buffers gone (its last descriptor closed): told,
   not waited for (dev/dribuf.c) */
void dri_buf_gone(const void *owner, uint64_t id)
{
    struct dri_host *h = (struct dri_host *)owner;
    if (h->dead)
        return;
    struct dri_req *q = kzalloc(sizeof *q);
    if (!q)
        return;                         /* (the server keeps what it would have dropped) */
    q->r.op = DRIHOST_BUFGONE;
    q->r.offset = id;
    q->nowait = 1;
    enqueue(h, q);
}

int drihost_poll(struct file *f)
{
    struct dri_host *h = f->priv;
    poll_key(h);
    return (h->queue ? POLLIN : 0) | POLLOUT;
}

long drihost_read(struct file *f, void *buf, uint64_t n)
{
    struct dri_host *h = f->priv;
    if (h->n < 0)
        return -EINVAL;
    while (!h->queue) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (sleep_on(h) < 0) {
            if (h->queue)
                wakeup_one(h);          /* (woken for one it does not take: another reader) */
            return -EINTR;
        }
    }
    struct dri_req *q = h->queue;
    if (n < sizeof q->r + q->r.size)
        return -EINVAL;                 /* (it stays queued) */
    unqueue(h, q);
    if (h->queue)
        wakeup_one(h);                  /* (more waiting: the next reader) */
    memcpy(buf, &q->r, sizeof q->r);
    if (q->r.size)
        memcpy((char *)buf + sizeof q->r, q->in, q->r.size);
    long done = (long)(sizeof q->r + q->r.size);
    if (q->nowait) {
        req_free(q);
    } else {
        q->state = Q_OPEN;
        q->next = h->open;
        h->open = q;
    }
    return done;
}

static struct dri_req *find_open(struct dri_host *h, uint64_t id, int take)
{
    for (struct dri_req **pp = &h->open; *pp; pp = &(*pp)->next)
        if ((*pp)->r.id == id) {
            struct dri_req *q = *pp;
            if (take)
                *pp = q->next;
            return q;
        }
    return 0;
}

/* the server's answer to an mmap: memory it holds, checked against its
   own descriptors */
static long take_map(struct dri_req *q, const struct drihost_map *m)
{
    struct file *sf = fd_peek(m->fd);
    if (!sf)
        return -EBADF;
    if (m->kind == DRIHOST_MAP_FILE) {
        if (sf->kind != FILE_INODE || !sf->inode || (sf->inode->mode & S_IFMT) != S_IFREG)
            return -EINVAL;
        if ((m->offset & (PAGE_SIZE - 1)))
            return -EINVAL;
        if ((q->r.flags & PROT_WRITE) && (sf->flags & O_ACCMODE) != O_RDWR)
            return -EACCES;             /* (no more than the server itself may) */
        sf->refs++;
        q->mapf = sf;
        return 0;
    }
    if (m->kind == DRIHOST_MAP_VFIO) {
        int wc;
        uint64_t pa = vfio_dev_phys(sf, m->offset, q->r.len, &wc);
        if (!pa)
            return -EINVAL;
        q->mappa = pa;
        q->mapwc = wc;                  /* (the offset says: a BAR, or its WC alias) */
        sf->refs++;
        q->mapdev = sf;
        return 0;
    }
    return -EINVAL;
}

long drihost_write(struct file *f, const void *buf, uint64_t n)
{
    struct dri_host *h = f->priv;
    struct drihost_reply rep;
    if (n < sizeof rep)
        return -EINVAL;
    memcpy(&rep, buf, sizeof rep);
    if (rep.size > n - sizeof rep || rep.size > MAXREAD)
        return -EINVAL;
    struct dri_req *q = find_open(h, rep.id, 1);
    if (!q)
        return -ENOENT;
    if (q->abandoned) {                 /* (its client gave up: the answer goes nowhere) */
        req_free(q);
        return (long)n;
    }
    const char *data = (const char *)buf + sizeof rep;
    long r = rep.result;
    long ret = (long)n;
    if (r >= 0 && q->r.op == DRIHOST_MMAP) {
        if (rep.size < sizeof q->map) {
            r = ret = -EINVAL;
        } else {
            memcpy(&q->map, data, sizeof q->map);
            long e = take_map(q, &q->map);
            if (e < 0)
                r = ret = e;            /* (the client fails too: it must not wait forever) */
        }
    } else if (r >= 0 && rep.size) {
        if (!(q->out = kmalloc(rep.size))) {
            r = -ENOMEM;
        } else {
            memcpy(q->out, data, rep.size);
            q->outsize = rep.size;
        }
    }
    if (r < -4095 || r > 0x7FFFFFFF)
        r = -EINVAL;
    q->result = r;
    q->state = Q_DONE;
    unreserve_all(q);
    q->caller = 0;                      /* (its memory: out of reach from here on) */
    if (q->mm) {
        mm_drop(q->mm);
        q->mm = 0;
    }
    wakeup(q);
    return ret;
}

/* an open ioctl of the server's and its client, still waiting */
static struct dri_req *open_ioctl(struct dri_host *h, uint64_t id)
{
    struct dri_req *q = find_open(h, id, 0);
    return q && q->r.op == DRIHOST_IOCTL && q->caller && q->mm && q->caller->mm == q->mm ? q : 0;
}

/* fences and buffers only, either way (the server's gate, its other
   files, are never the client's; the client's other files never the
   server's) */
static int passable(struct file *f)
{
    return f && (f->kind == FILE_FENCE || f->kind == FILE_DMABUF);
}

static long give_fd(struct dri_host *h, unsigned long arg)
{
    struct drihost_fd a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.flags & ~(uint32_t)DRIHOST_FD_CLOEXEC)
        return -EINVAL;
    struct file *f = fd_get(a.fd);
    if (!passable(f))
        return -EINVAL;
    struct dri_req *q = open_ioctl(h, a.id);
    if (!q)
        return -ENOENT;
    f->refs++;
    int fd = fd_install_in(q->caller, f, (a.flags & DRIHOST_FD_CLOEXEC) != 0);
    if (fd < 0)
        file_put(f);
    return fd;
}

static long take_fd(struct dri_host *h, unsigned long arg)
{
    struct drihost_fd a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.flags)
        return -EINVAL;
    struct dri_req *q = open_ioctl(h, a.id);
    if (!q)
        return -ENOENT;
    struct fdtable *t = q->caller->fdt;
    struct file *f = t && a.fd >= 0 && a.fd < NFILE ? t->files[a.fd] : 0;
    if (!passable(f))
        return f ? -EINVAL : -EBADF;
    f->refs++;
    int fd = fd_install(f, 0, 1);
    if (fd < 0)
        file_put(f);
    return fd;
}

/* Linux's get_unused_fd_flags, then fd_install (or put_unused_fd), from
   the server: the driver writes a fence's number into the client's
   arguments (an atomic commit's OUT_FENCE_PTR) before the fence is made.
   The number is the client's lowest free one, kept from everything else
   (open, dup2: EBUSY) until filled or freed, at the latest when the
   request is answered. */
static long reserve_fd(struct dri_host *h, unsigned long arg)
{
    struct drihost_fd a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.flags & ~(uint32_t)DRIHOST_FD_CLOEXEC)
        return -EINVAL;
    struct dri_req *q = open_ioctl(h, a.id);
    if (!q)
        return -ENOENT;
    struct fdtable *t = q->caller->fdt;
    if (!t || (q->rfdt && q->rfdt != t))
        return -EBADF;
    if (q->nres == MAXRES)
        return -EMFILE;
    uint64_t n = q->caller->rlim[7].cur;
    int limit = n < NFILE ? (int)n : NFILE;
    for (int fd = 0; fd < limit; fd++)
        if (!t->files[fd] && !t->reserved[fd]) {
            t->reserved[fd] = 1;
            if (!q->rfdt) {
                q->rfdt = t;
                t->refs++;
            }
            q->rcloexec[q->nres] = (a.flags & DRIHOST_FD_CLOEXEC) != 0;
            q->res[q->nres++] = fd;
            return fd;
        }
    return -EMFILE;
}

static long install_fd(struct dri_host *h, unsigned long arg)
{
    struct drihost_installfd a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.pad[0] | a.pad[1])
        return -EINVAL;
    struct dri_req *q = open_ioctl(h, a.id);
    if (!q)
        return -ENOENT;
    int i = 0;
    while (i < q->nres && q->res[i] != a.target)
        i++;
    if (i == q->nres)
        return -EBADF;                  /* (not one it promised this call) */
    struct file *f = 0;
    if (a.fd >= 0 && !passable(f = fd_get(a.fd)))
        return -EINVAL;
    struct fdtable *t = q->rfdt;
    t->reserved[a.target] = 0;
    if (f) {
        f->refs++;
        t->files[a.target] = f;
        t->cloexec[a.target] = q->rcloexec[i];
    }
    q->res[i] = q->res[--q->nres];
    q->rcloexec[i] = q->rcloexec[q->nres];
    return 0;
}

static long userptr(struct dri_host *h, unsigned long arg)
{
    struct drihost_userptr a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.flags & ~(uint32_t)DRIHOST_USERPTR_WRITE)
        return -EINVAL;
    struct dri_req *q = open_ioctl(h, a.id);
    if (!q)
        return -ENOENT;
    /* the client's memory held while its pages are pinned (a fault may
       sleep: the call may end meanwhile; what was pinned still is the
       client's, and the server's file of it stands) */
    struct proc *t = q->caller;
    struct mm *m = q->mm;
    m->refs++;
    long r = dribuf_userptr(t, m, a.addr, a.size, (a.flags & DRIHOST_USERPTR_WRITE) != 0, 1);
    mm_drop(m);
    return r;
}

static long access_client(struct dri_host *h, unsigned long arg)
{
    struct drihost_access a;
    if (copy_from_user(&a, arg, sizeof a))
        return -EFAULT;
    if (a.len > MAXACCESS)
        return -EINVAL;
    char *bounce = kmalloc(PAGE_SIZE);
    if (!bounce)
        return -ENOMEM;
    long r = 0;
    for (uint64_t done = 0; done < a.len && r == 0;) {
        /* looked up each time: a copy can sleep, and the client may give
           up (a signal) or its answer may come meanwhile */
        uint64_t k = a.len - done < PAGE_SIZE ? a.len - done : PAGE_SIZE;
        if (a.write && copy_from_user(bounce, a.buf + done, k)) {
            r = -EFAULT;
            break;
        }
        struct dri_req *q = find_open(h, a.id, 0);
        if (!q || q->r.op != DRIHOST_IOCTL || !q->caller || !q->mm) {
            r = -ENOENT;
            break;
        }
        /* its own hold on the client's memory: the access may sleep (a
           fault), and another of the server's threads answer meanwhile */
        struct proc *t = q->caller;
        struct mm *m = q->mm;
        m->refs++;
        long got = uvm_access(t, m, a.addr + done, bounce, k, a.write != 0, 0);
        mm_drop(m);
        if (got != (long)k)
            r = -EFAULT;
        else if (!a.write && copy_to_user(a.buf + done, bounce, k))
            r = -EFAULT;
        done += k;
    }
    kfree(bounce);
    return r;
}

/* a DRM server's nodes, made, or (its server gone) removed, as Linux's
   drm_dev_unregister: a card nobody serves is not offered (X chose
   modesetting on a /dev/dri/card0 whose driver had ended, not the
   framebuffer; ticket 0065). Opens already made keep their files. */
static void make_nodes(int n, int make)
{
    struct inode *ip;
    char name[24], rname[24];
    ksnprintf(name, sizeof name, "dri/card%d", n);
    ksnprintf(rname, sizeof rname, "dri/renderD%d", 128 + n);
    cred_kernel(1);                     /* (the kernel's nodes, not the server's) */
    if (make) {
        fs_create(fs_ipath(mount_devroot()), "dri", S_IFDIR | 0755, &ip);
        fs_mknod(fs_ipath(mount_devroot()), name, S_IFCHR | 0660, DEV(DRI_MAJOR, n));
        fs_mknod(fs_ipath(mount_devroot()), rname, S_IFCHR | 0666, DEV(DRI_MAJOR, 128 + n));
    } else {
        fs_unlink(fs_ipath(mount_devroot()), name);
        fs_unlink(fs_ipath(mount_devroot()), rname);
    }
    cred_kernel(0);
}

/* a video or sound server's nodes, made (or, gone, removed): Linux's names,
   numbers and groups (udev's rules: video 27, audio 18) */
static void kind_nodes(struct dri_host *h, int make)
{
    int kind = h->kind, n = h->n;
    static const struct { const char *fmt; uint32_t sub; } snd[] = {
        { "snd/controlC%d", 0 }, { "snd/pcmC%dD0p", 16 }, { "snd/pcmC%dD0c", 24 } };
    char name[32];
    struct inode *ip;
    cred_kernel(1);
    int k = kind == DRIHOST_KIND_VIDEO ? 1 : 3;
    if (make && kind == DRIHOST_KIND_SOUND)
        fs_create(fs_ipath(mount_devroot()), "snd", S_IFDIR | 0755, &ip);
    for (int i = 0; i < k; i++) {
        uint32_t rdev;
        if (kind == DRIHOST_KIND_VIDEO) {
            ksnprintf(name, sizeof name, "video%d", n);
            rdev = DEV(VIDEO_MAJOR, n);
        } else {
            ksnprintf(name, sizeof name, snd[i].fmt, n);
            rdev = DEV(SOUND_MAJOR, (uint32_t)n * 32 + snd[i].sub);
        }
        if (!make) {
            fs_unlink(fs_ipath(mount_devroot()), name);
            continue;
        }
        if (fs_mknod(fs_ipath(mount_devroot()), name, S_IFCHR | 0660, rdev) == 0 &&
            fs_lookup(fs_ipath(mount_devroot()), name, &ip) == 0)
            ip->gid = kind == DRIHOST_KIND_VIDEO ? 27 : 18;
    }
    cred_kernel(0);
    if (make)                           /* (/sys and the events after the nodes: udev finds them made) */
        sysfs_class_add(kind, n, h->usb.idx >= 0 ? &h->usb : 0);
    else
        sysfs_class_remove(kind, n, h->usb.idx >= 0 ? &h->usb : 0);
}

long drihost_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    struct dri_host *h = f->priv;
    switch (req) {
    case DRIHOST_NEW: {
        if (!h->admin)
            return -EPERM;
        struct file *g;
        long r = drihost_open(&g, O_RDWR | (int)(arg & O_NONBLOCK));
        if (r < 0)
            return r;
        ((struct dri_host *)g->priv)->admin = 1;
        g->inode = f->inode;
        if (f->inode)
            file_hold_inode(g, f->inode);   /* (as an open of /dev/dri-host: its node held) */
        int fd = fd_install(g, 0, (arg & 02000000) != 0);   /* (O_CLOEXEC) */
        if (fd < 0)
            file_close(g);
        return fd;
    }
    case DRIHOST_REGISTER_KIND: {
        struct drihost_register r;
        if (!h->admin && !capable(CAP_SYS_ADMIN))
            return -EPERM;
        if (copy_from_user(&r, arg, sizeof r))
            return -EFAULT;
        if (r.kind == DRIHOST_KIND_DRM)
            return drihost_ioctl(f, DRIHOST_REGISTER, r.n);
        if (h->n >= 0 || r.kind >= NKIND)
            return -EINVAL;
        uint32_t most = r.kind == DRIHOST_KIND_SOUND ? NSOUND : NHOST;
        if (r.n == DRIHOST_ANY) {
            for (r.n = 0; r.n < most && hosts_of[r.kind][r.n]; r.n++)
                ;
            if (r.n == most)
                return -ENOSPC;
        }
        if (r.n >= most)
            return -EINVAL;
        if (hosts_of[r.kind][r.n])
            return -EBUSY;
        hosts_of[r.kind][r.n] = h;
        h->kind = (int)r.kind;
        h->n = (int)r.n;
        kind_nodes(h, 1);
        kprintf("rainyday: dri: %s%u served by pid %d\n", r.kind == DRIHOST_KIND_VIDEO ? "video" : "sound card ",
                r.n, current->tgid);
        return (long)r.n;
    }
    case DRIHOST_REGISTER:
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        if (h->n >= 0 || arg >= NHOST)
            return -EINVAL;
        if (hosts[arg])
            return -EBUSY;
        hosts[arg] = h;
        h->n = (int)arg;
        make_nodes((int)arg, 1);
        sysfs_drm_add((uint32_t)arg, h->slot[0] ? h->slot : 0);
        sysfs_drm_add(128u + (uint32_t)arg, h->slot[0] ? h->slot : 0);
        kprintf("rainyday: dri: card%d served by pid %d\n", (int)arg, current->tgid);
        return 0;
    case DRIHOST_USBDEVICE: {
        struct drihost_usbdevice u;
        if (!h->admin && !capable(CAP_SYS_ADMIN))
            return -EPERM;
        if (copy_from_user(&u, arg, sizeof u))
            return -EFAULT;
        if (h->n >= 0)
            return -EBUSY;              /* (before DRIHOST_REGISTER_KIND) */
        if (u.ifnum > 255)
            return -EINVAL;
        struct file *g = fd_peek(u.fd);
        int config;
        int idx = g ? usbfs_file_dev(g, h->usb.name, sizeof h->usb.name, &config) : -EBADF;
        if (idx < 0)
            return -EINVAL;             /* (only a device the server has open itself) */
        h->usb.idx = idx;
        h->usb.ifno = (int)u.ifnum;
        h->usb.config = config;
        return 0;
    }
    case DRIHOST_DEVICE: {
        struct file *g = fd_peek((long)arg);
        struct pci_dev d;
        if (!g || vfio_dev_pci(g, &d) < 0)
            return -EINVAL;             /* (only a device gated to the server itself) */
        if (h->n >= 0)
            return -EBUSY;              /* (before DRIHOST_REGISTER) */
        ksnprintf(h->slot, sizeof h->slot, "0000:%02x:%02x.%x", d.bus, d.dev, d.fn);
        return 0;
    }
    case DRIHOST_HOTPLUG:
        if (h->n < 0)
            return -EINVAL;
        sysfs_drm_change((uint32_t)h->n, h->slot[0] ? h->slot : 0);
        return 0;
    case DRIHOST_ACCESS:
        return access_client(h, arg);
    case DRIHOST_FENCE:
        return dribuf_fence_new(h, 1);
    case DRIHOST_CONSOLE: {
        struct drihost_console c;
        if (copy_from_user(&c, arg, sizeof c))
            return -EFAULT;
        struct file *g = fd_peek(c.fd);
        int wc = 0;
        if (!g || c.bpp != 32 || !c.height || c.pitch > (1u << 20) || c.height > 16384)
            return -EINVAL;
        if (g->kind == FILE_INODE)      /* a buffer in memory (a memfd's pages) */
            return console_mem(h, g, &c);
        /* (inside the server's own gated device, a prefetchable BAR's WC
           alias: VRAM, never its registers) */
        uint64_t pa = vfio_dev_phys(g, c.offset, (uint64_t)c.pitch * c.height, &wc);
        if (!pa || !wc)
            return -EINVAL;
        if (h->console)
            return -EBUSY;
        if (screen_attach(pa, c.width, c.height, c.pitch, c.bpp) < 0)
            return -EBUSY;              /* (the screen is someone else's, or the format not one it draws) */
        h->console = pa;
        fb_driver_attach(pa, g, 0, 0, c.width, c.height, c.pitch);   /* (/dev/fb0: that buffer; g held) */
        fb_node();
        return 0;
    }
    case DRIHOST_DRAWN:                 /* (the console drew, or a program on /dev/fb0) */
        return h->console && (screen_drawn() | fb_driver_drawn());
    case DRIHOST_SIGNAL: {
        struct drihost_signal s;
        if (copy_from_user(&s, arg, sizeof s))
            return -EFAULT;
        return dribuf_fence_signal(h, s.fd, s.status);
    }
    case DRIHOST_DMABUF: {
        struct drihost_dmabuf d;
        if (copy_from_user(&d, arg, sizeof d))
            return -EFAULT;
        return dribuf_dmabuf_new(h, &d, 1);
    }
    case DRIHOST_BUFID: {
        struct file *b = fd_get((long)arg);
        return b && b->kind == FILE_DMABUF ? (long)dribuf_id(b) : -EINVAL;
    }
    case DRIHOST_GIVEFD:
        return give_fd(h, arg);
    case DRIHOST_TAKEFD:
        return take_fd(h, arg);
    case DRIHOST_RESERVEFD:
        return reserve_fd(h, arg);
    case DRIHOST_INSTALLFD:
        return install_fd(h, arg);
    case DRIHOST_USERPTR:
        return userptr(h, arg);
    case DRIHOST_READY: {
        struct drihost_ready rd;
        if (copy_from_user(&rd, arg, sizeof rd))
            return -EFAULT;
        for (struct dri_client *c = h->clients; c; c = c->next)
            if (c->id == rd.client) {
                c->events = rd.events;
                poll_wake_key(c);
                return 0;
            }
        return -ENOENT;
    }
    }
    return -ENOTTY;
}

void dri_make_nodes(void)
{
    fs_mknod(fs_ipath(mount_devroot()), "dri-host", S_IFCHR | 0600, DEV_DRIHOST);
}

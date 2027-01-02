/* Rainyday: what a DRM server (dev/dri.c) hands its clients besides
   answers, as Linux's DRM drivers do (the unit CONFIG_DRI; ticket 0064,
   docs/gpu.md):

   - fences (sync_file): a descriptor that becomes readable once the GPU
     work it stands for is done. The server makes one (DRIHOST_FENCE) and
     signals it (DRIHOST_SIGNAL, only its own); a client polls it, merges
     two (SYNC_IOC_MERGE) and asks how they stand (SYNC_IOC_FILE_INFO). A
     server that ends signals what it left, with -ENODEV: nobody waits
     for good.
   - buffers (dma-buf): a descriptor for memory the server holds (a memfd
     of its own, a range of a device gated to it), checked as an mmap
     answer is. Whoever has it maps it (mmap, lseek for its size), passes
     it on (a compositor, another card's server) and gives it back.
   - userptr: pages of a client, named in one of its open ioctls (a GPU
     driver's USERPTR call), pinned and given to the server as a sealed
     file of its own: it maps them, or a device reaches them through the
     gate. The client keeps using them; pinned, a fork of the client does
     not take them from it (as for DMA: the child gets copies). Only the
     range the client's call names, only during that call; the grant
     then lasts while the server keeps the file (Linux's userptr BOs).

   The descriptors pass between a server and its client only while one of
   the client's ioctls is open, and only of these two kinds: the server
   never gives a client anything else of its own (its gate, its files),
   never takes anything else of the client's. */
#include <stdint.h>
#include <linux/types.h>
#include <rainyday/drihost.h>
#include "dri.h"
#include "vfio.h"
#include "../fs.h"
#include "../proc.h"
#include "../mm.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "asm/clock.h"

#ifndef O_ACCMODE
#define O_ACCMODE 3
#define O_RDWR    2
#define O_CLOEXEC 02000000
#endif
#define MAXPT    16                     /* fences in one sync_file (a merge of more: EINVAL) */
#define MAXUSERPTR (1ULL << 30)         /* one userptr's most */

/* ---- fences ------------------------------------------------------------ */

struct fence_pt {
    struct fence_pt *next;              /* all of them (a server's end signals its own) */
    int refs;                           /* the sync_files holding it */
    const void *owner;                  /* the server that signals it */
    int signaled;
    int32_t status;                     /* once signaled: 1, or an error */
    uint64_t when;                      /* and when (ns since boot) */
};

struct syncf {
    int n;
    struct fence_pt *pt[MAXPT];
    char name[32];
};

static struct fence_pt *points;
static void bufs_forget(const void *owner);
static long dbuf_install(const void *owner, struct file *back, uint64_t off, uint64_t size, int rw, int cloexec);
static uint64_t next_obj = 1;

static void pt_put(struct fence_pt *p)
{
    if (--p->refs)
        return;
    for (struct fence_pt **pp = &points; *pp; pp = &(*pp)->next)
        if (*pp == p) {
            *pp = p->next;
            break;
        }
    kfree(p);
}

static struct file *fence_file(struct syncf *s)
{
    struct file *f = file_new(FILE_FENCE, O_RDWR);
    if (!f) {
        for (int i = 0; i < s->n; i++)
            pt_put(s->pt[i]);
        kfree(s);
        return 0;
    }
    f->priv = s;
    return f;
}

static int install(struct file *f, int cloexec)
{
    int fd = fd_install(f, 0, cloexec);
    if (fd < 0)
        file_put(f);
    return fd;
}

/* DRIHOST_FENCE: a new fence, not signaled, the server's to signal */
long dribuf_fence_new(const void *owner, int cloexec)
{
    struct syncf *s = kzalloc(sizeof *s);
    struct fence_pt *p = kzalloc(sizeof *p);
    if (!s || !p) {
        kfree(s);
        kfree(p);
        return -ENOMEM;
    }
    p->refs = 1;
    p->owner = owner;
    p->next = points;
    points = p;
    s->n = 1;
    s->pt[0] = p;
    memcpy(s->name, "rainyday-dri", 13);
    struct file *f = fence_file(s);
    return f ? install(f, cloexec) : -ENOMEM;
}

static void pt_signal(struct fence_pt *p, int32_t status)
{
    if (p->signaled)
        return;
    p->signaled = 1;
    p->status = status;
    p->when = clock_ns();
}

/* DRIHOST_SIGNAL: every fence of the file the server's, signaled with
   status (0: done; an error: failed) */
long dribuf_fence_signal(const void *owner, long fd, int32_t status)
{
    struct file *f = fd_get(fd);
    if (!f || f->kind != FILE_FENCE)
        return -EINVAL;
    if (status > 0 || status < -4095)
        return -EINVAL;
    struct syncf *s = f->priv;
    for (int i = 0; i < s->n; i++)
        if (s->pt[i]->owner != owner)
            return -EPERM;              /* (another server's fence: not this one's to say) */
    for (int i = 0; i < s->n; i++)
        pt_signal(s->pt[i], status ? status : 1);
    wakeup(&poll_chan);
    return 0;
}

/* a server gone: what it never signaled fails; its buffers' ends are
   nobody's news */
void dribuf_owner_gone(const void *owner)
{
    int any = 0;
    for (struct fence_pt *p = points; p; p = p->next)
        if (p->owner == owner) {
            if (!p->signaled) {
                pt_signal(p, -ENODEV);
                any = 1;
            }
            p->owner = 0;
        }
    bufs_forget(owner);
    if (any)
        wakeup(&poll_chan);
}

static int sync_status(const struct syncf *s)
{
    int st = 1;
    for (int i = 0; i < s->n; i++) {
        if (s->pt[i]->signaled && s->pt[i]->status < 0)
            return s->pt[i]->status;    /* (an error wins, as Linux's) */
        if (!s->pt[i]->signaled)
            st = 0;
    }
    return st;
}

struct sync_merge_k {
    char name[32];
    int32_t fd2, fence;
    uint32_t flags, pad;
};

struct sync_fence_info_k {
    char obj_name[32], driver_name[32];
    int32_t status;
    uint32_t flags;
    uint64_t timestamp_ns;
};

struct sync_file_info_k {
    char name[32];
    int32_t status;
    uint32_t flags, num_fences, pad;
    uint64_t sync_fence_info;
};

#define IOC(dir, type, nr, size) (((uint32_t)(dir) << 30) | ((uint32_t)(size) << 16) | ((type) << 8) | (nr))
#define SYNC_IOC_MERGE        IOC(3, '>', 3, sizeof(struct sync_merge_k))
#define SYNC_IOC_FILE_INFO    IOC(3, '>', 4, sizeof(struct sync_file_info_k))
#define SYNC_IOC_SET_DEADLINE IOC(1, '>', 5, 16)
#define DMA_BUF_IOCTL_SYNC    IOC(1, 'b', 0, 8)
#define DMA_BUF_SET_NAME_A    IOC(1, 'b', 1, 4)
#define DMA_BUF_SET_NAME_B    IOC(1, 'b', 1, 8)

static long sync_merge(struct syncf *a, unsigned long arg)
{
    struct sync_merge_k m;
    if (copy_from_user(&m, arg, sizeof m))
        return -EFAULT;
    if (m.flags || m.pad)
        return -EINVAL;
    struct file *g = fd_get(m.fd2);
    if (!g || g->kind != FILE_FENCE)
        return -EINVAL;
    struct syncf *b = g->priv, *s = kzalloc(sizeof *s);
    if (!s)
        return -ENOMEM;
    for (int k = 0; k < 2; k++) {
        struct syncf *from = k ? b : a;
        for (int i = 0; i < from->n; i++) {
            int dup = 0;
            for (int j = 0; j < s->n; j++)
                dup |= s->pt[j] == from->pt[i];
            if (dup)
                continue;
            if (s->n == MAXPT) {
                for (int j = 0; j < s->n; j++)
                    pt_put(s->pt[j]);
                kfree(s);
                return -EINVAL;
            }
            s->pt[s->n++] = from->pt[i];
            from->pt[i]->refs++;
        }
    }
    memcpy(s->name, m.name, sizeof s->name);
    s->name[sizeof s->name - 1] = 0;
    struct file *f = fence_file(s);
    if (!f)
        return -ENOMEM;
    int fd = install(f, 1);
    if (fd < 0)
        return fd;
    m.fence = fd;
    if (copy_to_user(arg, &m, sizeof m)) {
        fdtab_clear(current->fdt, fd);
        file_close(f);
        return -EFAULT;
    }
    return 0;
}

static long sync_info(struct syncf *s, unsigned long arg)
{
    struct sync_file_info_k in;
    if (copy_from_user(&in, arg, sizeof in))
        return -EFAULT;
    if (in.flags || in.pad)
        return -EINVAL;
    if (in.num_fences && in.num_fences < (uint32_t)s->n)
        return -EINVAL;
    if (in.num_fences)
        for (int i = 0; i < s->n; i++) {
            struct sync_fence_info_k fi;
            memset(&fi, 0, sizeof fi);
            memcpy(fi.obj_name, "fence", 6);
            memcpy(fi.driver_name, "rainyday-dri", 13);
            fi.status = s->pt[i]->signaled ? s->pt[i]->status : 0;
            fi.timestamp_ns = s->pt[i]->when;
            if (copy_to_user(in.sync_fence_info + (uint64_t)i * sizeof fi, &fi, sizeof fi))
                return -EFAULT;
        }
    memcpy(in.name, s->name, sizeof in.name);
    in.status = sync_status(s);
    in.num_fences = (uint32_t)s->n;
    return copy_to_user(arg, &in, sizeof in) ? -EFAULT : 0;
}

/* ---- buffers ----------------------------------------------------------- */

struct dbuf {
    struct dbuf *next;                  /* all of them (a server's end forgets it owned them) */
    const void *owner;                  /* the server told when the last reference goes, or 0 */
    struct file *back;                  /* the server's memfd, or its gated device (held); 0: an object */
    uint64_t off, size;
    int rw;                             /* the server may write it: so may who maps it */
    uint64_t id;                        /* (DRIHOST_BUFID tells the server which of its own) */
    char name[32];
};

static struct dbuf *bufs;

static void bufs_forget(const void *owner)
{
    for (struct dbuf *d = bufs; d; d = d->next)
        if (d->owner == owner)
            d->owner = 0;
}

/* DRIHOST_DMABUF: [off, off + size) of the server's memfd or gated device;
   once its last descriptor closes (the server's own too), the server is
   told (DRIHOST_BUFGONE) */
long dribuf_dmabuf_new(const void *owner, const struct drihost_dmabuf *a, int cloexec)
{
    if (a->kind == DRIHOST_OBJECT)
        return a->fd != -1 || a->offset || a->size ? -EINVAL : dbuf_install(owner, 0, 0, 0, 0, cloexec);
    struct file *sf = fd_get(a->fd);
    if (!sf)
        return -EBADF;
    if (!a->size || ((a->offset | a->size) & (PAGE_SIZE - 1)) || a->offset + a->size < a->offset)
        return -EINVAL;
    int rw;
    if (a->kind == DRIHOST_MAP_FILE) {
        if (sf->kind != FILE_INODE || !sf->inode || (sf->inode->mode & S_IFMT) != S_IFREG ||
            a->offset + a->size > PAGE_ROUND_UP(sf->inode->size))
            return -EINVAL;
        rw = (sf->flags & O_ACCMODE) == O_RDWR &&
             !(sf->inode->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE));
    } else if (a->kind == DRIHOST_MAP_VFIO) {
        int wc;
        if (!vfio_dev_phys(sf, a->offset, a->size, &wc))
            return -EINVAL;
        rw = (sf->flags & O_ACCMODE) == O_RDWR;
    } else {
        return -EINVAL;
    }
    return dbuf_install(owner, sf, a->offset, a->size, rw, cloexec);
}

/* a dma-buf of [off, off + size) of back (held from here on), or of no
   memory (back 0: an object of the server's) */
static long dbuf_install(const void *owner, struct file *back, uint64_t off, uint64_t size, int rw, int cloexec)
{
    struct dbuf *d = kzalloc(sizeof *d);
    struct file *f = d ? file_new(FILE_DMABUF, O_RDWR) : 0;
    if (!f) {
        kfree(d);
        return -ENOMEM;
    }
    if (back)
        back->refs++;
    d->back = back;
    d->off = off;
    d->size = size;
    d->rw = rw;
    d->id = next_obj++;
    d->owner = owner;
    d->next = bufs;
    bufs = d;
    f->priv = d;
    return install(f, cloexec);
}

uint64_t dribuf_id(struct file *f)
{
    return f->kind == FILE_DMABUF ? ((struct dbuf *)f->priv)->id : 0;
}

int64_t dribuf_lseek(struct file *f, int64_t off, int whence)
{
    struct dbuf *d = f->priv;
    int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)f->off : whence == 2 ? (int64_t)d->size : -1;
    if (base < 0 || base + off < 0)
        return -EINVAL;
    f->off = (uint64_t)(base + off);
    return (int64_t)f->off;
}

/* a buffer's mmap: its memfd's pages (*mapf, held, at *foff) or its
   device's (*pa, *wc), as dev/dri.c's dri_mmap answers */
long dribuf_mmap(struct file *f, uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff,
                 uint64_t *pa, int *wc, struct file **devf)
{
    struct dbuf *d = f->priv;
    *mapf = 0;
    *pa = 0;
    *wc = 0;
    *devf = 0;
    if (f->kind != FILE_DMABUF || !d->back)
        return -ENODEV;                 /* (an object: no memory) */
    if ((off & (PAGE_SIZE - 1)) || !len || off >= d->size || PAGE_ROUND_UP(len) > d->size - off)
        return -EINVAL;
    if ((prot & PROT_WRITE) && !d->rw)
        return -EACCES;
    if (d->back->kind == FILE_VFIO_DEV) {
        *pa = vfio_dev_phys(d->back, d->off + off, len, wc);
        if (!*pa)
            return -ENODEV;
        d->back->refs++;                /* (the mapping holds the device) */
        *devf = d->back;
        return 0;
    }
    d->back->refs++;
    *mapf = d->back;
    *foff = d->off + off;
    return 0;
}

/* ---- both ---------------------------------------------------------------- */

long dribuf_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    if (f->kind == FILE_FENCE) {
        struct syncf *s = f->priv;
        if (req == SYNC_IOC_MERGE)
            return sync_merge(s, arg);
        if (req == SYNC_IOC_FILE_INFO)
            return sync_info(s, arg);
        if (req == SYNC_IOC_SET_DEADLINE)
            return 0;                   /* (a hint; the server's clock is its own) */
        return -ENOTTY;
    }
    struct dbuf *d = f->priv;
    if (req == DMA_BUF_IOCTL_SYNC) {
        uint64_t fl;
        if (copy_from_user(&fl, arg, sizeof fl))
            return -EFAULT;
        /* the CPU's view: the same memory, coherent (write-back RAM,
           or a device's uncached or write-combined) */
        return fl & ~7ULL ? -EINVAL : 0;
    }
    if (req == DMA_BUF_SET_NAME_A || req == DMA_BUF_SET_NAME_B) {
        char n[32];
        long k = uvm_strncpy(current, n, arg, sizeof n);
        if (k < 0)
            return -EFAULT;
        memcpy(d->name, n, sizeof n);
        d->name[sizeof d->name - 1] = 0;
        return 0;
    }
    return -ENOTTY;
}

int dribuf_poll(struct file *f)
{
    if (f->kind == FILE_FENCE)
        return sync_status(f->priv) ? POLLIN : 0;
    return POLLIN | POLLOUT;            /* a buffer: no implicit fences (the server's are explicit) */
}

void dribuf_close(struct file *f)
{
    if (!f->priv)
        return;
    if (f->kind == FILE_FENCE) {
        struct syncf *s = f->priv;
        for (int i = 0; i < s->n; i++)
            pt_put(s->pt[i]);
        kfree(s);
    } else {
        struct dbuf *d = f->priv;
        for (struct dbuf **pp = &bufs; *pp; pp = &(*pp)->next)
            if (*pp == d) {
                *pp = d->next;
                break;
            }
        if (d->owner)
            dri_buf_gone(d->owner, d->id);
        if (d->back)
            file_put(d->back);
        kfree(d);
    }
    f->priv = 0;
}

/* ---- userptr ------------------------------------------------------------- */

/* [addr, addr + len) of t (its memory m, as held), each page made
   present and its own (a write fault for a writable private one, as for
   DMA) and pinned; a sealed file of them for the server, read-only
   unless write and t may write them */
long dribuf_userptr(struct proc *t, struct mm *m, uint64_t addr, uint64_t len, int write, int cloexec)
{
    if (!len || ((addr | len) & (PAGE_SIZE - 1)) || !same_colour(addr, 0) || len > MAXUSERPTR || addr + len < addr || addr + len > USER_TOP)
        return -EINVAL;
    struct inode *ip = fs_anon_file(0600, "dri-userptr");
    if (!ip)
        return -ENOMEM;
    ip->memfd = 1;
    ip->pinned = 1;
    ip->seals = F_SEAL_SEAL | F_SEAL_GROW | F_SEAL_SHRINK | (write ? 0 : F_SEAL_WRITE);
    ip->uid = current->euid;
    ip->gid = current->egid;
    long r = fs_ensure_pages(ip, len / PAGE_SIZE) < 0 ? -ENOMEM : 0;
    for (uint64_t o = 0; o < len && r == 0; o += PAGE_SIZE) {
        uint64_t va = addr + o, pa = 0;
        /* looked up each time: a fault may sleep, t exit or change its map */
        struct vma *v = t->mm == m ? uvm_find(t, va) : 0;
        r = -EFAULT;
        /* only memory t may write, write-faulted: a private page its own
           copy, a shared one a file t may write anyway. Never a page of a
           read-only file mapping or the zero page: the device (or its
           driver) could write it whatever the server's file says, into
           the cached copy of a file t may only read (Linux's Dirty
           Pipe/Dirty Wrap class; design rule, docs/design.md) */
        if (v && (v->prot & PROT_READ) && (v->prot & PROT_WRITE) && !(v->flags & VMA_IO) &&
            uvm_fault_wait(t, va, 1) == 0 && t->mm == m &&
            (pa = PAGE_ROUND_DOWN(uvm_lookup(t, va))) && frame_is_ram(pa)) {
            frame_pin(pa);              /* (unpinned when the file goes: fs_inode_free) */
            ip->pages[o / PAGE_SIZE] = pa;
            r = 0;
        }
    }
    ip->size = len;
    struct file *f = r == 0 ? file_open_inode(ip, write ? O_RDWR : 0) : 0;
    if (!f) {
        fs_inode_free(ip);              /* (what was pinned, unpinned) */
        return r < 0 ? r : -ENOMEM;
    }
    return install(f, cloexec);
}

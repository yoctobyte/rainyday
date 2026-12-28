/* Rainyday: loop devices, /dev/loop0 .. loop7: a file seen as a disk.
   LOOP_SET_FD or LOOP_CONFIGURE binds one to an open file (from an
   offset, up to a size limit), LOOP_CLR_FD lets it go; with
   LO_FLAGS_AUTOCLEAR it goes by itself once nothing uses the device (its
   last close, or the unmount of what was mounted on it).
   /dev/loop-control answers LOOP_CTL_GET_FREE. */
#include <stdint.h>
#include "blk.h"
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../uaccess.h"

#define NLOOP 8

#define LOOP_SET_FD        0x4C00
#define LOOP_CLR_FD        0x4C01
#define LOOP_SET_STATUS    0x4C02
#define LOOP_GET_STATUS    0x4C03
#define LOOP_SET_STATUS64  0x4C04
#define LOOP_GET_STATUS64  0x4C05
#define LOOP_CHANGE_FD     0x4C06
#define LOOP_SET_CAPACITY  0x4C07
#define LOOP_SET_DIRECT_IO 0x4C08
#define LOOP_SET_BLOCK_SIZE 0x4C09
#define LOOP_CONFIGURE     0x4C0A
#define LOOP_CTL_ADD       0x4C80
#define LOOP_CTL_REMOVE    0x4C81
#define LOOP_CTL_GET_FREE  0x4C82

#define LO_FLAGS_READ_ONLY 1
#define LO_FLAGS_AUTOCLEAR 4
#define LO_FLAGS_PARTSCAN  8
#define LO_FLAGS_DIRECT_IO 16
#define LO_SETTABLE        (LO_FLAGS_AUTOCLEAR | LO_FLAGS_PARTSCAN)

struct loop_info64 {
    uint64_t lo_device, lo_inode, lo_rdevice, lo_offset, lo_sizelimit;
    uint32_t lo_number, lo_encrypt_type, lo_encrypt_key_size, lo_flags;
    uint8_t lo_file_name[64], lo_crypt_name[64], lo_encrypt_key[32];
    uint64_t lo_init[2];
};

struct loop_config {
    uint32_t fd, block_size;
    struct loop_info64 info;
    uint64_t reserved[8];
};

struct loop {
    struct blkdev *d;
    struct file *f;                     /* the file it shows; 0: unbound */
    uint64_t offset, sizelimit;
    uint32_t flags;
    char name[64];                      /* the file's name, as given or found */
    int opens;                          /* descriptors of the device */
    int busy;                           /* loop_rw calls in the file now */
    int clearing;                       /* unbind under way (it sleeps); 2: synced, no new I/O */
};

static struct loop loops[NLOOP];

/* the size it shows: the file's from the offset, limited, in sectors */
static struct blkdev *backing_dev(struct loop *l)
{
    return l->f && l->f->kind == FILE_BLOCK ? blk_find(l->f->inode->rdev) : 0;
}

static uint64_t size_of(struct loop *l)
{
    struct blkdev *b = backing_dev(l);
    uint64_t size = b ? b->sectors * 512 : l->f->inode->size;
    size = size > l->offset ? size - l->offset : 0;
    if (l->sizelimit && l->sizelimit < size)
        size = l->sizelimit;
    return size / blk_lbsize(l->d) * blk_lbsize(l->d) / 512;   /* (whole logical blocks) */
}

/* the file's I/O may sleep (a disk under it), and LOOP_CLR_FD come from
   another thread meanwhile: busy holds the file until it is done (unbind
   waits for it; ticket 0023) */
static int loop_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    struct loop *l = d->priv;
    struct file *f = l->f;
    if (!f || l->clearing == 2)
        return -ENXIO;
    uint64_t off = l->offset + sector * 512, n = (uint64_t)nsect * 512;
    l->busy++;
    int r = 0;
    struct blkdev *b = backing_dev(l);
    if (b) {                            /* over a disk or partition (losetup -o on /dev/sdb) */
        long got = b->gone ? -EIO : blkdev_rw(b, off, buf, n, write);
        if (got < 0)
            r = -EIO;
        else if ((uint64_t)got < n) {
            if (write)
                r = -EIO;
            else
                memset((uint8_t *)buf + got, 0, n - (uint64_t)got);
        }
    } else if (write) {
        r = fs_write(f->inode, off, buf, n) == (long)n ? 0 : -EIO;
    } else {
        long got = fs_read(f->inode, off, buf, n);
        if (got < 0)
            r = -EIO;
        else if ((uint64_t)got < n)
            memset((uint8_t *)buf + got, 0, n - (uint64_t)got);   /* past the end: zeros */
    }
    if (--l->busy == 0)
        wakeup(&l->busy);
    return r;
}

/* discard (0222): a hole punched in the file (its blocks freed, read as
   zeros), as Linux's loop; over a disk, the disk told in turn */
static int loop_discard(struct blkdev *d, uint64_t sector, uint64_t nsect)
{
    struct loop *l = d->priv;
    struct file *f = l->f;
    if (!f || l->clearing == 2)
        return -ENXIO;
    uint64_t off = l->offset + sector * 512, n = nsect * 512;
    l->busy++;
    struct blkdev *b = backing_dev(l);
    int r = b ? (b->gone ? -EIO : blk_discard(b, off / 512, nsect)) : fs_punch(f->inode, off, n, 0);
    if (--l->busy == 0)
        wakeup(&l->busy);
    return r == -EOPNOTSUPP ? 0 : r;    /* (a file or disk that cannot: nothing freed, nothing wrong) */
}

void loop_init(void)
{
    for (int i = 0; i < NLOOP; i++) {
        char name[8];
        ksnprintf(name, sizeof name, "loop%d", i);
        loops[i].d = blk_add(name, DEV(LOOP_MAJOR, i), 0, 0, loop_rw, &loops[i]);
        if (loops[i].d) {               /* loopNpM: 259:(N*16+M), its own minors none */
            loops[i].d->part_rdev = DEV(BLKEXT_MAJOR, i * VD_MINORS);
            loops[i].d->noparts = 1;
            loops[i].d->discard = loop_discard;
            loops[i].d->discard_gran = 8;   /* (whole pages of the file: a hole, not zeros written) */
        }
    }
}

/* the writes sync, then I/O still in the file finishes (both sleep:
   clearing keeps a second unbind, and a new binding, out meanwhile) */
static void unbind(struct loop *l)
{
    struct blkdev *d = l->d;
    l->clearing = 1;
    bsync_dev(d);
    l->clearing = 2;
    while (l->busy)
        sleep_nointr(&l->busy);
    blk_drop_parts(d);                  /* (written above) */
    d->noparts = 1;
    bcache_drop_disk(d);                /* (no sleep from here to the size's change) */
    d->bsize = 0;
    d->sectors = 0;
    d->readonly = 0;
    d->lbsize = 0;
    struct file *f = l->f;
    l->f = 0;
    l->offset = l->sizelimit = 0;
    l->flags = 0;
    l->name[0] = 0;
    l->clearing = 0;
    file_close(f);
}

/* a logical block size a loop takes: a power of two, 512 to a page (Linux's blk_validate_block_size) */
static int block_size_ok(uint64_t bs)
{
    return bs >= 512 && bs <= 4096 && (bs & (bs - 1)) == 0;
}

/* LO_FLAGS_PARTSCAN: its partitions found (loop0p1 ..), as Linux's loop_reread_partitions */
static void partscan(struct loop *l)
{
    if (!(l->flags & LO_FLAGS_PARTSCAN) || !l->d->noparts)
        return;
    l->d->noparts = 0;
    blk_rescan(l->d);
}

static int bind(struct loop *l, int fd, const struct loop_info64 *info)
{
    if (l->f)
        return -EBUSY;
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE && f->kind != FILE_BLOCK)
        return -EINVAL;
    if (f->kind == FILE_INODE && (f->inode->mode & S_IFMT) != S_IFREG)
        return -EINVAL;
    if (f->kind == FILE_BLOCK) {        /* a loop over a device: not over itself, nor a loop above it */
        struct blkdev *b = blk_find(f->inode->rdev);
        if (!b)
            return -ENXIO;
        for (int depth = 0; b && depth <= NLOOP; depth++) {   /* (down a loop on a loop, in turn) */
            if (b == l->d)
                return -EINVAL;
            struct blkdev *next = 0;
            for (int i = 0; i < NLOOP; i++)
                if (loops[i].d == b && loops[i].f && loops[i].f->kind == FILE_BLOCK)
                    next = blk_find(loops[i].f->inode->rdev);
            b = next;
        }
    }
    f->refs++;
    l->f = f;
    l->offset = info ? info->lo_offset : 0;
    l->sizelimit = info ? info->lo_sizelimit : 0;
    l->flags = info ? info->lo_flags & (LO_SETTABLE | LO_FLAGS_READ_ONLY) : 0;
    if ((f->flags & 3) == 0)            /* opened read-only: the device is too */
        l->flags |= LO_FLAGS_READ_ONLY;
    if (info && info->lo_file_name[0])
        ksnprintf(l->name, sizeof l->name, "%s", (const char *)info->lo_file_name);
    else if (fs_name(f->mnt, f->inode, l->name, sizeof l->name) < 0)
        l->name[0] = 0;
    l->d->readonly = (l->flags & LO_FLAGS_READ_ONLY) != 0;
    l->d->sectors = size_of(l);
    partscan(l);
    return 0;
}

static void info_of(struct loop *l, struct loop_info64 *info)
{
    memset(info, 0, sizeof *info);
    info->lo_device = l->f->inode->dev;
    info->lo_inode = l->f->inode->ino;
    info->lo_offset = l->offset;
    info->lo_sizelimit = l->sizelimit;
    info->lo_number = l->d->rdev & 0xFF;
    info->lo_flags = l->flags;
    memcpy(info->lo_file_name, l->name, sizeof info->lo_file_name);
}

/* the old LOOP_GET_STATUS / LOOP_SET_STATUS layout: Linux's __kernel_old_dev_t
   (asm/layout.h: ARCH_OLD_DEV_T) and longs in it */
#ifndef ARCH_OLD_DEV_T
#define ARCH_OLD_DEV_T uint32_t
#endif
#ifdef USER_ILP32
typedef uint32_t ulong_t;
#else
typedef uint64_t ulong_t;
#endif
struct loop_info {
    int32_t lo_number;
    ARCH_OLD_DEV_T lo_device;
    ulong_t lo_inode;
    ARCH_OLD_DEV_T lo_rdevice;
    int32_t lo_offset, lo_encrypt_type, lo_encrypt_key_size, lo_flags;
    char lo_name[64];
    uint8_t lo_encrypt_key[32];
    ulong_t lo_init[2];
    char reserved[4];
};
_Static_assert(sizeof(struct loop_info) == (sizeof(ulong_t) == 4 ? 140 : sizeof(ARCH_OLD_DEV_T) == 8 ? 168 : 160), "loop_info");

/* a loop device's own ioctls; -ENOTTY for the others */
long loop_ioctl(struct blkdev *d, uint64_t req, unsigned long arg)
{
    if (!d || (d->rdev >> 8) != LOOP_MAJOR)
        return -ENOTTY;
    struct loop *l = d->priv;
    switch (req) {
    case LOOP_SET_FD:
        return bind(l, (int)arg, 0);
    case LOOP_CONFIGURE: {
        struct loop_config c;
        if (copy_from_user(&c, arg, sizeof c))
            return -EFAULT;
        c.info.lo_file_name[sizeof c.info.lo_file_name - 1] = 0;
        if (c.block_size && !block_size_ok(c.block_size))
            return -EINVAL;
        if (l->f)
            return -EBUSY;
        d->lbsize = c.block_size > 512 ? c.block_size : 0;
        long r = bind(l, (int)c.fd, &c.info);
        if (r < 0)
            d->lbsize = 0;
        return r;
    }
    case LOOP_CLR_FD:
        if (!l->f)
            return -ENXIO;
        if (l->clearing)
            return -EBUSY;
        if (mount_uses(d) || l->opens > 1 || blk_parts_held(d)) {
            l->flags |= LO_FLAGS_AUTOCLEAR;     /* (as Linux: held, it goes at the last close or unmount;
                                                   a FUSE server lingers a moment after its umount) */
            return 0;
        }
        unbind(l);
        return 0;
    case LOOP_GET_STATUS64: {
        if (!l->f)
            return -ENXIO;
        struct loop_info64 i;
        info_of(l, &i);
        return copy_to_user(arg, &i, sizeof i);
    }
    case LOOP_GET_STATUS: {
        if (!l->f)
            return -ENXIO;
        struct loop_info64 i;
        info_of(l, &i);
        struct loop_info oi, *o = &oi;
        memset(o, 0, sizeof *o);
        o->lo_number = (int32_t)i.lo_number;
        o->lo_device = (ARCH_OLD_DEV_T)i.lo_device;
        o->lo_inode = (ulong_t)i.lo_inode;
        o->lo_offset = (int32_t)i.lo_offset;
        o->lo_flags = (int32_t)i.lo_flags;
        memcpy(o->lo_name, i.lo_file_name, sizeof o->lo_name);
        return copy_to_user(arg, o, sizeof *o);
    }
    case LOOP_SET_STATUS64: {
        struct loop_info64 ii, *i = &ii;
        if (copy_from_user(i, arg, sizeof *i))     /* (in first, as Linux) */
            return -EFAULT;
        if (!l->f)
            return -ENXIO;
        if (l->clearing)
            return -EBUSY;
        if (i->lo_offset != l->offset || i->lo_sizelimit != l->sizelimit) {
            if (mount_uses(d))
                return -EBUSY;
            bsync_dev(d);
            bcache_forget(d, 0, d->sectors);
            l->offset = i->lo_offset;
            l->sizelimit = i->lo_sizelimit;
            d->sectors = size_of(l);
            if (!d->noparts)
                blk_rescan(d);          /* (its table moved with it) */
        }
        l->flags = (l->flags & ~(uint32_t)LO_SETTABLE) | (i->lo_flags & LO_SETTABLE) |
                   (l->flags & LO_FLAGS_PARTSCAN);     /* (once on, as Linux: not cleared) */
        i->lo_file_name[sizeof i->lo_file_name - 1] = 0;
        if (i->lo_file_name[0])
            ksnprintf(l->name, sizeof l->name, "%s", (const char *)i->lo_file_name);
        partscan(l);
        return 0;
    }
    case LOOP_SET_STATUS: {
        struct loop_info ii, *i = &ii;
        if (copy_from_user(i, arg, sizeof *i))
            return -EFAULT;
        if (!l->f)
            return -ENXIO;
        l->flags = (l->flags & ~(uint32_t)LO_SETTABLE) | ((uint32_t)i->lo_flags & LO_SETTABLE) |
                   (l->flags & LO_FLAGS_PARTSCAN);
        partscan(l);
        return 0;
    }
    case LOOP_SET_CAPACITY:
        if (!l->f)
            return -ENXIO;
        d->sectors = size_of(l);
        return 0;
    case LOOP_SET_DIRECT_IO:
        return l->f ? 0 : -ENXIO;
    case LOOP_SET_BLOCK_SIZE:
        if (!l->f)
            return -ENXIO;
        if (!block_size_ok(arg))
            return -EINVAL;
        if (arg == blk_lbsize(d))
            return 0;
        if (mount_uses(d) || blk_parts_held(d) || l->clearing)
            return -EBUSY;
        bcache_drop_disk(d);            /* (written, waited for, forgotten: none comes back before the next sleep) */
        if (mount_uses(d) || blk_parts_held(d) || l->clearing || !l->f)
            return -EBUSY;              /* (taken meanwhile) */
        d->bsize = 0;                   /* (the cache's blocks of it: made again at their size) */
        d->lbsize = arg > 512 ? (uint32_t)arg : 0;
        d->sectors = size_of(l);
        return 0;
    case LOOP_CHANGE_FD:
        return -EINVAL;
    }
    return -ENOTTY;
}

/* /dev/loop-control */
long loop_ctl_ioctl(uint64_t req, uint64_t arg)
{
    switch (req) {
    case LOOP_CTL_GET_FREE:
        for (int i = 0; i < NLOOP; i++)
            if (!loops[i].f)
                return i;
        return -ENOSPC;
    case LOOP_CTL_ADD:
        return (int64_t)arg >= 0 && arg < NLOOP ? -EEXIST : -ENOSPC;
    case LOOP_CTL_REMOVE:
        if ((int64_t)arg < 0 || arg >= NLOOP)
            return -ENODEV;
        return loops[arg].f ? -EBUSY : 0;
    }
    return -ENOTTY;
}

/* a descriptor of d opened or closed; a released device with
   LO_FLAGS_AUTOCLEAR goes */
void loop_open(struct blkdev *d, int delta)
{
    if (d)
        d = d->disk;                    /* (a partition's opens hold its loop) */
    if (!d || (d->rdev >> 8) != LOOP_MAJOR)
        return;
    struct loop *l = d->priv;
    l->opens += delta;
    loop_released(d);
}

void loop_released(struct blkdev *d)
{
    if (d)
        d = d->disk;
    if (!d || (d->rdev >> 8) != LOOP_MAJOR)
        return;
    struct loop *l = d->priv;
    if (l->f && !l->clearing && (l->flags & LO_FLAGS_AUTOCLEAR) && l->opens <= 0 && !mount_uses(d) &&
        !blk_parts_held(d))
        unbind(l);
}

/* /sys/block/loopN/loop/backing_file */
const char *loop_backing(struct blkdev *d)
{
    struct loop *l = d->priv;
    return l->f ? l->name : 0;
}

/* the others beside it */
int loop_value(struct blkdev *d, int what, uint64_t *v)
{
    struct loop *l = d->priv;
    if (!l->f)
        return -1;
    *v = what == 0 ? (l->flags & LO_FLAGS_AUTOCLEAR) != 0 : what == 1 ? l->offset : what == 2 ? l->sizelimit : 0;
    return 0;
}

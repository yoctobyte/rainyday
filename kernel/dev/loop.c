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
};

static struct loop loops[NLOOP];

/* the size it shows: the file's from the offset, limited, in sectors */
static uint64_t size_of(struct loop *l)
{
    uint64_t size = l->f->inode->size;
    size = size > l->offset ? size - l->offset : 0;
    if (l->sizelimit && l->sizelimit < size)
        size = l->sizelimit;
    return size / 512;
}

static int loop_rw(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    struct loop *l = d->priv;
    if (!l->f)
        return -ENXIO;
    uint64_t off = l->offset + sector * 512, n = (uint64_t)nsect * 512;
    if (write)
        return fs_write(l->f->inode, off, buf, n) == (long)n ? 0 : -EIO;
    long r = fs_read(l->f->inode, off, buf, n);
    if (r < 0)
        return -EIO;
    if ((uint64_t)r < n)
        memset((uint8_t *)buf + r, 0, n - (uint64_t)r);  /* past the end: zeros */
    return 0;
}

void loop_init(void)
{
    for (int i = 0; i < NLOOP; i++) {
        char name[8];
        ksnprintf(name, sizeof name, "loop%d", i);
        loops[i].d = blk_add(name, DEV(LOOP_MAJOR, i), 0, 0, loop_rw, &loops[i]);
    }
}

static void unbind(struct loop *l)
{
    struct blkdev *d = l->d;
    bsync_dev(d);
    bcache_forget(d, 0, d->sectors);
    d->bsize = 0;
    d->sectors = 0;
    d->readonly = 0;
    file_close(l->f);
    l->f = 0;
    l->offset = l->sizelimit = 0;
    l->flags = 0;
    l->name[0] = 0;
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
    if (f->kind == FILE_BLOCK)
        return -EINVAL;                 /* a loop over a device: not yet */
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

/* the old LOOP_GET_STATUS / LOOP_SET_STATUS layout (x86-64) */
struct loop_info {
    int32_t lo_number;
    uint64_t lo_device;
    uint64_t lo_inode;
    uint64_t lo_rdevice;
    int32_t lo_offset, lo_encrypt_type, lo_encrypt_key_size, lo_flags;
    char lo_name[64];
    uint8_t lo_encrypt_key[32];
    uint64_t lo_init[2];
    char reserved[4];
};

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
        if (!uvm_range_ok(current, arg, sizeof(struct loop_config)))
            return -EFAULT;
        struct loop_config c;
        memcpy(&c, (const void *)arg, sizeof c);
        if (c.block_size && c.block_size != 512)
            return -EINVAL;             /* (512-byte sectors only) */
        return bind(l, (int)c.fd, &c.info);
    }
    case LOOP_CLR_FD:
        if (!l->f)
            return -ENXIO;
        if (mount_uses(d) || l->opens > 1)
            return -EBUSY;              /* (Linux: then it autoclears; here, refused) */
        unbind(l);
        return 0;
    case LOOP_GET_STATUS64: {
        if (!l->f)
            return -ENXIO;
        if (!uvm_range_ok(current, arg, sizeof(struct loop_info64)))
            return -EFAULT;
        info_of(l, (struct loop_info64 *)arg);
        return 0;
    }
    case LOOP_GET_STATUS: {
        if (!l->f)
            return -ENXIO;
        if (!uvm_range_ok(current, arg, sizeof(struct loop_info)))
            return -EFAULT;
        struct loop_info64 i;
        info_of(l, &i);
        struct loop_info *o = (struct loop_info *)arg;
        memset(o, 0, sizeof *o);
        o->lo_number = (int32_t)i.lo_number;
        o->lo_device = i.lo_device;
        o->lo_inode = i.lo_inode;
        o->lo_offset = (int32_t)i.lo_offset;
        o->lo_flags = (int32_t)i.lo_flags;
        memcpy(o->lo_name, i.lo_file_name, sizeof o->lo_name);
        return 0;
    }
    case LOOP_SET_STATUS64: {
        if (!l->f)
            return -ENXIO;
        if (!uvm_range_ok(current, arg, sizeof(struct loop_info64)))
            return -EFAULT;
        const struct loop_info64 *i = (const struct loop_info64 *)arg;
        if (i->lo_offset != l->offset || i->lo_sizelimit != l->sizelimit) {
            if (mount_uses(d))
                return -EBUSY;
            bsync_dev(d);
            bcache_forget(d, 0, d->sectors);
            l->offset = i->lo_offset;
            l->sizelimit = i->lo_sizelimit;
            d->sectors = size_of(l);
        }
        l->flags = (l->flags & ~(uint32_t)LO_SETTABLE) | (i->lo_flags & LO_SETTABLE);
        if (i->lo_file_name[0])
            ksnprintf(l->name, sizeof l->name, "%s", (const char *)i->lo_file_name);
        return 0;
    }
    case LOOP_SET_STATUS: {
        if (!l->f)
            return -ENXIO;
        if (!uvm_range_ok(current, arg, sizeof(struct loop_info)))
            return -EFAULT;
        const struct loop_info *i = (const struct loop_info *)arg;
        l->flags = (l->flags & ~(uint32_t)LO_SETTABLE) | ((uint32_t)i->lo_flags & LO_SETTABLE);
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
        return arg == 512 ? 0 : -EINVAL;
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
    if (!d || (d->rdev >> 8) != LOOP_MAJOR)
        return;
    struct loop *l = d->priv;
    l->opens += delta;
    loop_released(d);
}

void loop_released(struct blkdev *d)
{
    if (!d || (d->rdev >> 8) != LOOP_MAJOR)
        return;
    struct loop *l = d->priv;
    if (l->f && (l->flags & LO_FLAGS_AUTOCLEAR) && l->opens <= 0 && !mount_uses(d))
        unbind(l);
}

/* /sys/block/loopN/loop/backing_file */
const char *loop_backing(struct blkdev *d)
{
    struct loop *l = d->priv;
    return l->f ? l->name : 0;
}

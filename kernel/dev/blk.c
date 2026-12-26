/* Rainyday: the block devices. Each disk a driver finds is added here, and
   each partition on one (an MBR's, with logical ones in an extended
   partition from 5 on, or a GPT's); a partition's I/O is its disk's,
   moved by where the partition starts. Each has its node in devtmpfs. */
#include "../mm/swap.h"
#include <stdint.h>
#include "../endian.h"
#include "blk.h"
#include "../proc.h"
#include "../cgroup.h"
#include "../uabi.h"
#include "../fs.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../cred.h"
#include "../uaccess.h"

static struct blkdev devs[NBLKDEV];
static int ndevs;

static struct blkdev *slot_new(void);

struct blkdev *blk_add(const char *name, uint32_t rdev, uint64_t sectors, int readonly,
                       int (*rw)(struct blkdev *, uint64_t, void *, uint32_t, int), void *priv)
{
    struct blkdev *d = slot_new();
    if (!d)
        return 0;
    memset(d, 0, sizeof *d);
    ksnprintf(d->name, sizeof d->name, "%s", name);
    d->rdev = rdev;
    d->sectors = sectors;
    d->readonly = readonly;
    d->disk = d;
    d->rw = rw;
    d->priv = priv;
    return d;
}

/* a slot: a partition gone leaves one free */
static struct blkdev *slot_new(void)
{
    for (int i = 0; i < ndevs; i++)
        if (!devs[i].rw && !devs[i].gone)
            return &devs[i];
    return ndevs < NBLKDEV ? &devs[ndevs++] : 0;
}

struct blkdev *blk_add_part(struct blkdev *disk, int partno, uint64_t start, uint64_t sectors)
{
    if (partno < 1 || partno >= VD_MINORS || start >= disk->sectors || sectors == 0 ||
        sectors > disk->sectors - start)
        return 0;
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && devs[i].partno == partno)
            return 0;                   /* (a table naming one twice: the first) */
    struct blkdev *d = slot_new();
    if (!d)
        return 0;
    memset(d, 0, sizeof *d);
    /* vda1; a name ending in a digit takes a "p": loop0p1 */
    size_t k = strlen(disk->name);
    int digit = k && disk->name[k - 1] >= '0' && disk->name[k - 1] <= '9';
    ksnprintf(d->name, sizeof d->name, "%s%s%d", disk->name, digit ? "p" : "", partno);
    d->rdev = (disk->part_rdev ? disk->part_rdev : disk->rdev) + (uint32_t)partno;
    d->start = start;
    d->sectors = sectors;
    d->readonly = disk->readonly;
    d->partno = partno;
    d->disk = disk;
    d->rw = disk->rw;
    d->priv = disk->priv;
    return d;
}

struct blkdev *blk_find(uint32_t rdev)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rdev == rdev && devs[i].rw)
            return &devs[i];
    return 0;
}

struct blkdev *blk_named(const char *name)
{
    if (strncmp(name, "/dev/", 5) == 0)
        name += 5;
    for (int i = 0; i < ndevs; i++)
        if (strcmp(devs[i].name, name) == 0 && devs[i].rw)
            return &devs[i];
    return 0;
}

struct blkdev *blk_nth(int i)
{
    return i >= 0 && i < ndevs ? &devs[i] : 0;
}

int blk_io(struct blkdev *d, uint64_t sector, void *buf, uint32_t nsect, int write)
{
    if (d && d->disk && d->disk->gone)
        return -EIO;                    /* (its disk went: a filesystem still mounted on it reads nothing) */
    if (!d || !d->rw)
        return -ENXIO;
    if (nsect == 0 || nsect > blk_max(d) || sector >= d->sectors || nsect > d->sectors - sector)
        return -EINVAL;
    if (write && d->readonly)
        return -EROFS;
    if (write)
        d->disk->unflushed = 1;
    if (cgroup_io_on)
        cgroup_io(d->disk->rdev, (uint64_t)nsect * 512, write);     /* (io.max may hold it here) */
    if (current)
        current->iostall++;             /* (psi.c: waiting for a disk) */
    int r = d->disk->rw(d->disk, d->start + sector, buf, nsect, write);
    if (current)
        current->iostall--;
    return r;
}

int blk_discard(struct blkdev *d, uint64_t sector, uint64_t nsect)
{
    if (d && d->disk && d->disk->gone)
        return -EIO;
    if (!d || !d->disk || !d->disk->discard)
        return -EOPNOTSUPP;
    if (sector >= d->sectors || nsect > d->sectors - sector)
        return -EINVAL;
    if (d->readonly)
        return -EROFS;
    struct blkdev *k = d->disk;
    uint64_t g = k->discard_gran ? k->discard_gran : 1;
    uint64_t lo = d->start + sector, hi = lo + nsect;   /* (on the disk) */
    lo = (lo + g - 1) / g * g;
    hi = hi / g * g;
    uint64_t most = k->discard_max ? k->discard_max - k->discard_max % g : 0;
    if (k->discard_max && !most)
        most = g;
    int r = 0;
    if (current)
        current->iostall++;
    while (lo < hi && r == 0) {
        uint64_t n = hi - lo;
        if (most && n > most)
            n = most;
        r = k->discard(k, lo, n);
        lo += n;
    }
    if (current)
        current->iostall--;
    return r;
}

/* (sync, fsync and power off: what a disk said it wrote is on it) */
int blk_flush_all(int shutdown)
{
    int err = 0;
    for (int i = 0; i < ndevs; i++) {
        struct blkdev *d = &devs[i];
        if (!d->rw || d->disk != d || (!d->unflushed && !shutdown) || !d->flush)
            continue;
        d->unflushed = 0;               /* (before: a write while it flushes marks it again) */
        int r = d->flush(d);
        if (r < 0) {
            d->unflushed = 1;
            err = -EIO;
        }
        if (shutdown)
            kprintf("rainyday: %s: its write cache %s\n", d->name, r < 0 ? "NOT flushed" : "flushed");
    }
    return err;
}

/* ---- /dev ---- */

void blk_publish(struct blkdev *d)
{
    cred_kernel(1);
    fs_mknod(fs_ipath(mount_devroot()), d->name, S_IFBLK | 0660, d->rdev);
    cred_kernel(0);
    sysfs_block_add(d);                 /* (after boot: at boot sysfs_init makes them) */
}

static void unpublish(struct blkdev *d)
{
    sysfs_block_remove(d);
    cred_kernel(1);
    fs_unlink(fs_ipath(mount_devroot()), d->name);
    cred_kernel(0);
}

/* ---- partition tables ---- */

struct mbr_entry {
    uint8_t boot, chs1[3], type, chs2[3];
    uint32_t lba, count;
} __attribute__((packed));

static int is_extended(uint8_t type)
{
    return type == 0x05 || type == 0x0F || type == 0x85;
}

/* a partition table's block numbers are in the disk's logical blocks
   (a loop's may be 4096): k sectors each; what is read is the first
   sector of one, or the sector holding a GPT entry */
static uint64_t per_lba(struct blkdev *disk)
{
    return blk_lbsize(disk) / 512;
}

static void add_lba(struct blkdev *disk, int n, uint64_t lba, uint64_t count)
{
    uint64_t k = per_lba(disk);
    if (lba > disk->sectors / k || count > disk->sectors / k)
        return;
    blk_add_part(disk, n, lba * k, count * k);
}

/* the logical partitions in the extended one at ext (5, 6, ...) */
static void scan_logical(struct blkdev *disk, uint8_t *sec, uint64_t ext, uint64_t ext_count)
{
    uint64_t here = ext, k = per_lba(disk);
    for (int n = 5; n < VD_MINORS; n++) {
        if (here > disk->sectors / k || blk_io(disk, here * k, sec, 1, 0) < 0 || sec[510] != 0x55 ||
            sec[511] != 0xAA)
            return;
        struct mbr_entry e[2];
        memcpy(e, sec + 446, sizeof e);
        uint32_t next = to_le32(e[1].lba);
        if (e[0].type && e[0].count)
            add_lba(disk, n, here + to_le32(e[0].lba), to_le32(e[0].count));
        if (!is_extended(e[1].type) || !next || next >= ext_count)
            return;
        here = ext + next;          /* the next: relative to the extended one */
    }
}

static int scan_gpt(struct blkdev *disk, uint8_t *sec)
{
    uint64_t k = per_lba(disk);
    if (blk_io(disk, k, sec, 1, 0) < 0 || memcmp(sec, "EFI PART", 8) != 0)
        return 0;
    uint64_t lba;
    uint32_t count, esize;
    memcpy(&lba, sec + 72, 8);
    memcpy(&count, sec + 80, 4);
    memcpy(&esize, sec + 84, 4);
    lba = to_le64(lba), count = to_le32(count), esize = to_le32(esize);
    if (esize < 128 || esize > 512 || (512 % esize) != 0 || lba > disk->sectors / k)
        return 0;
    uint32_t per = 512 / esize;
    for (uint32_t i = 0; i < count && i + 1 < VD_MINORS; i++) {
        if (i % per == 0 && blk_io(disk, lba * k + i / per, sec, 1, 0) < 0)
            return 1;
        uint8_t *e = sec + (i % per) * esize;
        static const uint8_t zero[16];
        if (memcmp(e, zero, 16) == 0)
            continue;                   /* an unused entry */
        uint64_t first, last;
        memcpy(&first, e + 32, 8);
        memcpy(&last, e + 40, 8);
        first = to_le64(first), last = to_le64(last);
        if (last >= first)
            add_lba(disk, (int)(i + 1), first, last - first + 1);   /* named by its entry */
    }
    return 1;
}

/* the partitions on disk, as its table says now */
static void scan(struct blkdev *disk)
{
    uint8_t *sec = kmalloc(512);
    if (!sec)
        return;
    if (blk_io(disk, 0, sec, 1, 0) == 0 && sec[510] == 0x55 && sec[511] == 0xAA) {
        struct mbr_entry e[4];
        memcpy(e, sec + 446, sizeof e);
        if (e[0].type == 0xEE) {        /* a protective MBR: GPT */
            scan_gpt(disk, sec);
        } else if (!(e[0].boot & 0x7F) && !(e[1].boot & 0x7F) && !(e[2].boot & 0x7F) &&
                   !(e[3].boot & 0x7F)) {       /* (else a filesystem's boot sector) */
            for (int i = 0; i < 4; i++) {
                if (!e[i].type || !e[i].count)
                    continue;
                if (is_extended(e[i].type))
                    scan_logical(disk, sec, to_le32(e[i].lba), to_le32(e[i].count));
                else
                    add_lba(disk, i + 1, to_le32(e[i].lba), to_le32(e[i].count));
            }
        }
    }
    kfree(sec);
}

/* at boot: every disk's partitions, and the nodes of all */
void blk_scan_all(void)
{
    zram_init();                        /* (mm/swap.c: zram0, empty until its disksize is set) */
    int n = ndevs;
    for (int i = 0; i < n; i++)
        if (devs[i].rw && !devs[i].partno)
            scan(&devs[i]);
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw)
            blk_publish(&devs[i]);
}

/* a partition gone: its blocks forgotten (written first by the caller),
   its node and /sys entries, its slot free */
static void drop_part(struct blkdev *d)
{
    bcache_forget(d, 0, d->sectors);
    unpublish(d);
    d->rw = 0;
    d->rdev = 0;
    d->name[0] = 0;
    d->opens = 0;
}

/* held: open, or a filesystem mounted on it (Linux: open_partitions) */
static int part_busy(struct blkdev *d)
{
    return d->opens > 0 || mount_uses(d);
}

/* BLKRRPART: the table read again (not while a partition is held) */
int blk_rescan(struct blkdev *disk)
{
    if (disk->partno || disk->noparts)
        return -EINVAL;
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && devs[i].partno && part_busy(&devs[i]))
            return -EBUSY;
    bsync_dev(disk);
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && devs[i].partno)
            drop_part(&devs[i]);
    scan(disk);
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && devs[i].partno)
            blk_publish(&devs[i]);
    return 0;
}

int blk_parts_held(struct blkdev *disk)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && devs[i].partno && part_busy(&devs[i]))
            return 1;
    return 0;
}

void blk_drop_parts(struct blkdev *disk)
{
    bsync_dev(disk);
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && devs[i].partno)
            drop_part(&devs[i]);
}

/* ---- BLKPG: one partition added, removed or resized (what parted,
   sfdisk and systemd-repart tell the kernel instead of BLKRRPART) ---- */

#define BLKPG                   0x1269
#define BLKPG_ADD_PARTITION     1
#define BLKPG_DEL_PARTITION     2
#define BLKPG_RESIZE_PARTITION  3

struct blkpg_partition {
    int64_t start, length;              /* in bytes */
    int32_t pno;
    char devname[64], volname[64];
};

static struct blkdev *part_of(struct blkdev *disk, int pno)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && devs[i].partno == pno)
            return &devs[i];
    return 0;
}

/* another partition of disk over sectors [start, start+n) (Linux's partition_overlaps) */
static int overlaps(struct blkdev *disk, uint64_t start, uint64_t n, int skip)
{
    for (int i = 0; i < ndevs; i++) {
        struct blkdev *p = &devs[i];
        if (p->rw && p->disk == disk && p->partno && p->partno != skip &&
            p->start + p->sectors > start && start + n > p->start)
            return 1;
    }
    return 0;
}

long blk_pg(struct blkdev *disk, unsigned long arg)
{
    /* struct blkpg_ioctl_arg: op, flags, datalen, and a pointer to the partition */
    uint8_t a[UWORD == 4 ? 16 : 24];
    int32_t op;
    struct blkpg_partition pp;
    if (!capable(CAP_SYS_ADMIN))
        return -EACCES;
    if (copy_from_user(a, arg, sizeof a) ||
        copy_from_user(&pp, (unsigned long)get_word(a + sizeof a - UWORD), sizeof pp))
        return -EFAULT;
    if (disk->partno || disk->noparts)
        return -EINVAL;
    memcpy(&op, a, 4);
    int pno = pp.pno;
    if (pno <= 0 || pno >= VD_MINORS)
        return -EINVAL;
    if (op == BLKPG_DEL_PARTITION) {
        struct blkdev *p = part_of(disk, pno);
        if (!p)
            return -ENXIO;
        if (part_busy(p))
            return -EBUSY;
        bsync_dev(disk);
        drop_part(p);
        return 0;
    }
    if (op != BLKPG_ADD_PARTITION && op != BLKPG_RESIZE_PARTITION)
        return -EINVAL;
    if (pp.start < 0 || pp.length <= 0 || pp.start + pp.length < 0 ||
        (pp.start | pp.length) & (int64_t)(blk_lbsize(disk) - 1))
        return -EINVAL;
    uint64_t start = (uint64_t)pp.start / 512, n = (uint64_t)pp.length / 512;
    if (op == BLKPG_ADD_PARTITION) {
        if (part_of(disk, pno) || overlaps(disk, start, n, 0))
            return -EBUSY;
        struct blkdev *p = blk_add_part(disk, pno, start, n);
        if (!p)
            return -EINVAL;             /* (past the disk's end, or no slot) */
        blk_publish(p);
        return 0;
    }
    struct blkdev *p = part_of(disk, pno);
    if (!p)
        return -ENXIO;
    if (start != p->start)
        return -EINVAL;
    if (overlaps(disk, start, n, pno))
        return -EBUSY;
    if (start + n > disk->sectors || start + n < start)
        return -EINVAL;
    if (n < p->sectors) {
        bsync_dev(p);
        bcache_forget(p, n, p->sectors - n);
    }
    p->sectors = n;
    sysfs_block_change(p);
    return 0;
}

void blk_hot_add(struct blkdev *disk)
{
    scan(disk);
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk)
            blk_publish(&devs[i]);
}

/* the disk went (an eject): it and its partitions no longer found
   (lookups pass them), their nodes gone, their cached blocks dropped (no
   disk to write them to), their I/O failing; the slots kept, never
   reused, as a filesystem mounted on one still points there */
void blk_remove(struct blkdev *disk)
{
    for (int i = 0; i < ndevs; i++)
        if (devs[i].rw && devs[i].disk == disk && &devs[i] != disk) {
            unpublish(&devs[i]);
            devs[i].gone = 1;
        }
    unpublish(disk);
    disk->gone = 1;
    for (int i = 0; i < ndevs; i++)
        if (devs[i].gone && devs[i].disk == disk) {
            bcache_forget(&devs[i], 0, devs[i].sectors);
            devs[i].rw = 0;
        }
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* The disk or partition whose ext2/3/4 filesystem has this UUID (written
   as blkid writes it: 32 hex digits, dashes anywhere). Its superblock is
   1024 bytes in: the magic at 56 there, the UUID at 104. */
struct blkdev *blk_by_uuid(const char *uuid)
{
    uint8_t want[16];
    int n = 0;
    for (const char *c = uuid; *c; c++) {
        if (*c == '-')
            continue;
        int hi = hexval(c[0]), lo = c[1] ? hexval(c[1]) : -1;
        if (hi < 0 || lo < 0 || n == 16)
            return 0;
        want[n++] = (uint8_t)(hi << 4 | lo);
        c++;
    }
    if (n != 16)
        return 0;
    static uint8_t sb[512];
    for (int i = 0; blk_nth(i); i++) {
        struct blkdev *d = blk_nth(i);
        if (d->sectors < 4 || blk_io(d, 2, sb, 1, 0) < 0)
            continue;
        if (sb[56] == 0x53 && sb[57] == 0xEF && memcmp(sb + 104, want, 16) == 0)
            return d;
    }
    return 0;
}

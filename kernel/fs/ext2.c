/* Gibux: ext2, read and write. Blocks come through the block cache;
   inodes are read into a cache of struct inode the first time they are
   found and written back whenever they change. Directories are the linear
   kind (a dir_index tree is dropped when we change a directory, as old
   kernels did). Unsupported incompatible features refuse the mount;
   unknown read-only-compatible ones (checksums) make it read-only.
   One filesystem at a time, on the one block device. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../dev/blk.h"
#include "../mm.h"

#define EXT2_MAGIC 0xEF53
#define ROOT_INO   2

#define INCOMPAT_FILETYPE 0x0002
#define RO_SPARSE_SUPER   0x0001
#define RO_LARGE_FILE     0x0002
#define RO_BTREE_DIR      0x0004
#define INDEX_FL          0x00001000

#define FT_UNKNOWN 0
#define FT_REG     1
#define FT_DIR     2
#define FT_CHR     3
#define FT_BLK     4
#define FT_FIFO    5
#define FT_SOCK    6
#define FT_LNK     7

struct ext2_inode {
    uint16_t mode, uid;
    uint32_t size, atime, ctime, mtime, dtime;
    uint16_t gid, links;
    uint32_t blocks, flags, osd1;
    uint32_t block[15];
    uint32_t generation, file_acl, size_high, faddr;
    uint8_t osd2[12];
};
_Static_assert(sizeof(struct ext2_inode) == 128, "ext2 inode");

struct ext2_gd {
    uint32_t block_bitmap, inode_bitmap, inode_table;
    uint16_t free_blocks, free_inodes, used_dirs, pad;
    uint8_t reserved[12];
};
_Static_assert(sizeof(struct ext2_gd) == 32, "ext2 group descriptor");

struct ext2_dirent {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t name_len, file_type;
    char name[];
};

struct ext2_fs {
    uint32_t bsize, ipg, bpg, ngroups, inode_size, first_data_block, first_ino;
    uint32_t blocks_count, inodes_count;
    uint32_t sb_block, sb_off;          /* where the superblock lives in the cache */
    uint32_t gdt_block;
    int has_filetype, readonly;
    uint32_t dev;
    struct inode *root;
    struct inode **icache;              /* by inode number, grown on demand */
    uint32_t icap;
};

/* what struct inode->fsdata holds */
struct ext2_info {
    struct ext2_inode raw;
    uint32_t ino;
    int deleted;
};

static struct ext2_fs *fs;              /* the mounted one */
static struct fs_ops ext2_ops;

/* ---- blocks, groups, the superblock ---- */

static uint8_t *sb_field(struct buf *b, uint32_t off)
{
    return b->data + fs->sb_off + off;
}

/* adjust the free counts kept in the superblock */
static void sb_add(int dblocks, int dinodes)
{
    struct buf *b = bread(fs->sb_block);
    if (!b)
        return;
    *(uint32_t *)sb_field(b, 12) += (uint32_t)dblocks;
    *(uint32_t *)sb_field(b, 16) += (uint32_t)dinodes;
    bdirty(b);
    brelse(b);
}

static struct buf *gd_get(uint32_t g, struct ext2_gd **gd)
{
    uint32_t per = fs->bsize / 32;
    struct buf *b = bread(fs->gdt_block + g / per);
    if (b)
        *gd = (struct ext2_gd *)b->data + g % per;
    return b;
}

static uint32_t alloc_block(uint32_t goal_group)
{
    for (uint32_t i = 0; i < fs->ngroups; i++) {
        uint32_t g = (goal_group + i) % fs->ngroups;
        struct ext2_gd *gd;
        struct buf *gb = gd_get(g, &gd);
        if (!gb)
            return 0;
        if (gd->free_blocks == 0) {
            brelse(gb);
            continue;
        }
        struct buf *bm = bread(gd->block_bitmap);
        if (!bm) {
            brelse(gb);
            return 0;
        }
        uint32_t n = fs->bpg;
        if (g == fs->ngroups - 1)
            n = fs->blocks_count - fs->first_data_block - g * fs->bpg;
        for (uint32_t bit = 0; bit < n; bit++) {
            if (bm->data[bit / 8] & (1 << (bit % 8)))
                continue;
            bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
            bdirty(bm);
            brelse(bm);
            gd->free_blocks--;
            bdirty(gb);
            brelse(gb);
            sb_add(-1, 0);
            return fs->first_data_block + g * fs->bpg + bit;
        }
        brelse(bm);
        brelse(gb);
    }
    return 0;
}

static void free_block(uint32_t blk)
{
    if (blk < fs->first_data_block || blk >= fs->blocks_count)
        return;
    uint32_t g = (blk - fs->first_data_block) / fs->bpg;
    uint32_t bit = (blk - fs->first_data_block) % fs->bpg;
    struct ext2_gd *gd;
    struct buf *gb = gd_get(g, &gd);
    if (!gb)
        return;
    struct buf *bm = bread(gd->block_bitmap);
    if (bm) {
        if (bm->data[bit / 8] & (1 << (bit % 8))) {
            bm->data[bit / 8] &= (uint8_t)~(1 << (bit % 8));
            bdirty(bm);
            gd->free_blocks++;
            bdirty(gb);
            sb_add(1, 0);
        }
        brelse(bm);
    }
    brelse(gb);
}

static uint32_t alloc_inode(uint32_t goal_group, int dir)
{
    for (uint32_t i = 0; i < fs->ngroups; i++) {
        uint32_t g = (goal_group + i) % fs->ngroups;
        struct ext2_gd *gd;
        struct buf *gb = gd_get(g, &gd);
        if (!gb)
            return 0;
        if (gd->free_inodes == 0) {
            brelse(gb);
            continue;
        }
        struct buf *bm = bread(gd->inode_bitmap);
        if (!bm) {
            brelse(gb);
            return 0;
        }
        for (uint32_t bit = 0; bit < fs->ipg; bit++) {
            uint32_t ino = g * fs->ipg + bit + 1;
            if (ino < fs->first_ino || (bm->data[bit / 8] & (1 << (bit % 8))))
                continue;
            bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
            bdirty(bm);
            brelse(bm);
            gd->free_inodes--;
            if (dir)
                gd->used_dirs++;
            bdirty(gb);
            brelse(gb);
            sb_add(0, -1);
            return ino;
        }
        brelse(bm);
        brelse(gb);
    }
    return 0;
}

static void free_inode_bit(uint32_t ino, int dir)
{
    uint32_t g = (ino - 1) / fs->ipg, bit = (ino - 1) % fs->ipg;
    struct ext2_gd *gd;
    struct buf *gb = gd_get(g, &gd);
    if (!gb)
        return;
    struct buf *bm = bread(gd->inode_bitmap);
    if (bm) {
        if (bm->data[bit / 8] & (1 << (bit % 8))) {
            bm->data[bit / 8] &= (uint8_t)~(1 << (bit % 8));
            bdirty(bm);
            gd->free_inodes++;
            if (dir && gd->used_dirs)
                gd->used_dirs--;
            bdirty(gb);
            sb_add(0, 1);
        }
        brelse(bm);
    }
    brelse(gb);
}

/* ---- inodes ---- */

static struct ext2_info *info(struct inode *ip)
{
    return (struct ext2_info *)ip->fsdata;
}

static uint32_t ino_group(uint32_t ino)
{
    return (ino - 1) / fs->ipg;
}

/* the on-disk inode's place: its block, and the offset in it */
static int inode_loc(uint32_t ino, uint32_t *blk, uint32_t *off)
{
    uint32_t g = ino_group(ino), idx = (ino - 1) % fs->ipg;
    struct ext2_gd *gd;
    struct buf *gb = gd_get(g, &gd);
    if (!gb)
        return -EIO;
    uint64_t byte = (uint64_t)idx * fs->inode_size;
    *blk = gd->inode_table + (uint32_t)(byte / fs->bsize);
    *off = (uint32_t)(byte % fs->bsize);
    brelse(gb);
    return 0;
}

static uint32_t dev_from_raw(struct ext2_inode *r)
{
    uint32_t major, minor;
    if (r->block[0]) {                  /* the old encoding: major 8 bits, minor 8 bits */
        major = (r->block[0] >> 8) & 0xFF;
        minor = r->block[0] & 0xFF;
    } else {                            /* the new: minor low 8, major 12, minor high 12 */
        major = (r->block[1] >> 8) & 0xFFF;
        minor = (r->block[1] & 0xFF) | ((r->block[1] >> 12) & 0xFFF00);
    }
    return DEV(major, minor);
}

/* struct inode's fields into the raw copy, and that to disk */
static void inode_flush(struct inode *ip)
{
    struct ext2_info *in = info(ip);
    struct ext2_inode *r = &in->raw;
    r->mode = (uint16_t)ip->mode;
    r->uid = (uint16_t)ip->uid;         /* the high halves live in osd2 (Linux) */
    r->gid = (uint16_t)ip->gid;
    *(uint16_t *)(r->osd2 + 6) = (uint16_t)(ip->uid >> 16);
    *(uint16_t *)(r->osd2 + 8) = (uint16_t)(ip->gid >> 16);
    r->links = (uint16_t)ip->nlink;
    r->size = (uint32_t)ip->size;
    if ((ip->mode & S_IFMT) == S_IFREG)
        r->size_high = (uint32_t)(ip->size >> 32);
    r->mtime = r->ctime = (uint32_t)ip->mtime;
    r->blocks = (uint32_t)ip->blocks;
    if (fs->readonly)
        return;
    uint32_t blk, off;
    if (inode_loc(in->ino, &blk, &off) < 0)
        return;
    struct buf *b = bread(blk);
    if (!b)
        return;
    memcpy(b->data + off, r, sizeof *r);
    bdirty(b);
    brelse(b);
}

static long ext2_read(struct inode *ip, uint64_t off, void *buf, uint64_t n);
static int dir_lookup(struct inode *dir, const char *name, size_t len, struct inode **out);
static int dir_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                    uint32_t *mode);

static void icache_put(uint32_t ino, struct inode *ip)
{
    if (ino >= fs->icap) {
        uint32_t cap = fs->icap ? fs->icap : 256;
        while (cap <= ino)
            cap *= 2;
        struct inode **t = krealloc(fs->icache, cap * sizeof *t);
        if (!t)
            return;
        memset(t + fs->icap, 0, (cap - fs->icap) * sizeof *t);
        fs->icache = t;
        fs->icap = cap;
    }
    fs->icache[ino] = ip;
}

/* the inode, from the cache or the disk */
static struct inode *iget(uint32_t ino)
{
    if (ino == 0 || ino > fs->inodes_count)
        return 0;
    if (ino < fs->icap && fs->icache[ino])
        return fs->icache[ino];
    uint32_t blk, off;
    if (inode_loc(ino, &blk, &off) < 0)
        return 0;
    struct buf *b = bread(blk);
    if (!b)
        return 0;
    struct inode *ip = kzalloc(sizeof *ip);
    struct ext2_info *in = kzalloc(sizeof *in);
    if (!ip || !in) {
        kfree(ip);
        kfree(in);
        brelse(b);
        return 0;
    }
    memcpy(&in->raw, b->data + off, sizeof in->raw);
    brelse(b);
    in->ino = ino;
    struct ext2_inode *r = &in->raw;
    ip->fsdata = in;
    ip->ino = ino;
    ip->mode = r->mode;
    ip->uid = r->uid | (uint32_t)*(uint16_t *)(r->osd2 + 6) << 16;
    ip->gid = r->gid | (uint32_t)*(uint16_t *)(r->osd2 + 8) << 16;
    ip->nlink = r->links;
    ip->size = r->size;
    if ((r->mode & S_IFMT) == S_IFREG)
        ip->size |= (uint64_t)r->size_high << 32;
    ip->mtime = r->mtime;
    ip->blocks = r->blocks;
    ip->ops = &ext2_ops;
    ip->sb = fs;
    ip->dev = fs->dev;
    uint32_t type = ip->mode & S_IFMT;
    if (type == S_IFDIR) {
        ip->dyn_lookup = dir_lookup;
        ip->dyn_list = dir_list;
    } else if (type == S_IFCHR || type == 0060000) {
        ip->rdev = dev_from_raw(r);
    } else if (type == S_IFLNK) {
        uint64_t len = ip->size < 4096 ? ip->size : 4095;
        char *t = kmalloc(len + 1);
        if (t) {
            uint32_t data_blocks = r->blocks - (r->file_acl ? fs->bsize / 512 : 0);
            if (len < 60 && data_blocks == 0)
                memcpy(t, r->block, len);       /* a fast symlink */
            else if (ext2_read(ip, 0, t, len) != (long)len)
                len = 0;
            t[len] = 0;
            ip->link = t;
        }
    }
    icache_put(ino, ip);
    return ip;
}

/* ---- the block map ---- */

/* the disk block holding block n of the file; with create, allocate it
   (and any indirect blocks on the way). 0: a hole, or no space. */
static uint32_t bmap(struct inode *ip, uint32_t n, int create)
{
    struct ext2_info *in = info(ip);
    uint32_t per = fs->bsize / 4;
    uint32_t goal = ino_group(in->ino);
    if (n < 12) {
        if (!in->raw.block[n] && create) {
            uint32_t b = alloc_block(goal);
            if (!b)
                return 0;
            struct buf *z = bget_zero(b);
            brelse(z);
            in->raw.block[n] = b;
            ip->blocks += fs->bsize / 512;
        }
        return in->raw.block[n];
    }
    n -= 12;
    int levels;
    uint32_t *slot;
    if (n < per) {
        levels = 1;
        slot = &in->raw.block[12];
    } else if ((n -= per) < per * per) {
        levels = 2;
        slot = &in->raw.block[13];
    } else {
        n -= per * per;
        levels = 3;
        slot = &in->raw.block[14];
    }
    if (!*slot) {
        if (!create)
            return 0;
        uint32_t b = alloc_block(goal);
        if (!b)
            return 0;
        struct buf *z = bget_zero(b);
        brelse(z);
        *slot = b;
        ip->blocks += fs->bsize / 512;
    }
    uint32_t blk = *slot;
    for (int level = levels; level > 0; level--) {
        uint32_t div = 1;
        for (int i = 1; i < level; i++)
            div *= per;
        uint32_t idx = (n / div) % per;
        struct buf *b = bread(blk);
        if (!b)
            return 0;
        uint32_t *e = (uint32_t *)b->data + idx;
        if (!*e) {
            if (!create) {
                brelse(b);
                return 0;
            }
            uint32_t nb = alloc_block(goal);
            if (!nb) {
                brelse(b);
                return 0;
            }
            struct buf *z = bget_zero(nb);
            brelse(z);
            *e = nb;
            bdirty(b);
            ip->blocks += fs->bsize / 512;
        }
        blk = *e;
        brelse(b);
    }
    return blk;
}

/* free the blocks of an indirect tree from index first on; returns
   whether the whole tree went */
static int free_tree(struct inode *ip, uint32_t blk, int level, uint32_t first)
{
    uint32_t per = fs->bsize / 4;
    uint32_t span = 1;
    for (int i = 1; i < level; i++)
        span *= per;
    struct buf *b = bread(blk);
    if (!b)
        return 0;
    uint32_t *e = (uint32_t *)b->data;
    int all = 1;
    for (uint32_t i = 0; i < per; i++) {
        if (!e[i])
            continue;
        uint64_t lo = (uint64_t)i * span;
        if (lo + span <= first) {
            all = 0;                    /* wholly kept */
            continue;
        }
        uint32_t sub = first > lo ? (uint32_t)(first - lo) : 0;
        int gone;
        if (level == 1) {
            gone = 1;
            free_block(e[i]);
            ip->blocks -= fs->bsize / 512;
        } else {
            gone = free_tree(ip, e[i], level - 1, sub);
        }
        if (gone) {
            e[i] = 0;
            bdirty(b);
        } else {
            all = 0;
        }
    }
    brelse(b);
    if (all) {
        free_block(blk);
        ip->blocks -= fs->bsize / 512;
    }
    return all;
}

/* drop the file's blocks from block keep on */
static void free_from(struct inode *ip, uint32_t keep)
{
    struct ext2_info *in = info(ip);
    uint32_t per = fs->bsize / 4;
    for (uint32_t i = keep; i < 12; i++)
        if (in->raw.block[i]) {
            free_block(in->raw.block[i]);
            in->raw.block[i] = 0;
            ip->blocks -= fs->bsize / 512;
        }
    uint64_t base = 12;
    uint64_t spans[3] = { per, (uint64_t)per * per, (uint64_t)per * per * per };
    for (int l = 0; l < 3; l++) {
        uint32_t *slot = &in->raw.block[12 + l];
        if (*slot && keep < base + spans[l]) {
            uint32_t first = keep > base ? (uint32_t)(keep - base) : 0;
            if (free_tree(ip, *slot, l + 1, first))
                *slot = 0;
        }
        base += spans[l];
    }
}

/* ---- file data ---- */

static long ext2_read(struct inode *ip, uint64_t off, void *buf, uint64_t n)
{
    if (off >= ip->size)
        return 0;
    if (n > ip->size - off)
        n = ip->size - off;
    uint64_t done = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint32_t lb = (uint32_t)(pos / fs->bsize), in = (uint32_t)(pos % fs->bsize);
        uint64_t chunk = fs->bsize - in;
        if (chunk > n - done)
            chunk = n - done;
        uint64_t pg = pos / PAGE_SIZE;  /* a cached page is newer (mapped writes) */
        if (pg < ip->npages && ip->pages[pg]) {
            memcpy((char *)buf + done, (char *)P2V(ip->pages[pg]) + pos % PAGE_SIZE, chunk);
            done += chunk;
            continue;
        }
        uint32_t pb = bmap(ip, lb, 0);
        if (pb) {
            struct buf *b = bread(pb);
            if (!b)
                return done ? (long)done : -EIO;
            memcpy((char *)buf + done, b->data + in, chunk);
            brelse(b);
        } else {
            memset((char *)buf + done, 0, chunk);
        }
        done += chunk;
    }
    return (long)n;
}

/* ---- the page cache: file pages programs map (the ELF loader) ---- */

static int ext2_getpage(struct inode *ip, uint64_t index, uint64_t *pa)
{
    *pa = 0;
    if (index * PAGE_SIZE >= ip->size)
        return 0;
    if (index < ip->npages && ip->pages[index]) {
        *pa = ip->pages[index];
        return 0;
    }
    if (fs_ensure_pages(ip, index + 1) < 0)
        return -ENOMEM;
    uint64_t frame = frame_alloc();     /* zeroed: the tail past the end stays 0 */
    if (!frame)
        return -ENOMEM;
    if (ext2_read(ip, index * PAGE_SIZE, P2V(frame), PAGE_SIZE) < 0) {
        frame_free(frame);
        return -EIO;
    }
    ip->pages[index] = *pa = frame;
    return 0;
}

/* forget cached pages from index on; programs that map them keep theirs */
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

static void touch(struct inode *ip)
{
    extern uint64_t boot_epoch;
    ip->mtime = boot_epoch + ticks / HZ;
}

static long write_range(struct inode *ip, uint64_t off, const void *buf, uint64_t n,
                        int to_cache);

static long ext2_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n)
{
    return write_range(ip, off, buf, n, 1);
}

/* shared writable mappings changed cached pages: put them on the disk */
static int ext2_writeback(struct inode *ip)
{
    if (!fs || fs->readonly || ip->sb != fs)
        return 0;
    for (uint64_t i = 0; i < ip->npages && i * PAGE_SIZE < ip->size; i++) {
        if (!ip->pages[i])
            continue;
        uint64_t n = ip->size - i * PAGE_SIZE < PAGE_SIZE ? ip->size - i * PAGE_SIZE : PAGE_SIZE;
        long r = write_range(ip, i * PAGE_SIZE, P2V(ip->pages[i]), n, 0);
        if (r < 0)
            return (int)r;
    }
    return 0;
}

/* write file bytes to their blocks; to_cache: and to a cached page */
static long write_range(struct inode *ip, uint64_t off, const void *buf, uint64_t n,
                        int to_cache)
{
    if (fs->readonly)
        return -EROFS;
    if (n == 0)
        return 0;
    uint64_t done = 0;
    long err = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint32_t lb = (uint32_t)(pos / fs->bsize), in = (uint32_t)(pos % fs->bsize);
        uint64_t chunk = fs->bsize - in;
        if (chunk > n - done)
            chunk = n - done;
        uint32_t pb = bmap(ip, lb, 1);
        if (!pb) {
            err = -ENOSPC;
            break;
        }
        struct buf *b = bread(pb);
        if (!b) {
            err = -EIO;
            break;
        }
        memcpy(b->data + in, (const char *)buf + done, chunk);
        bdirty(b);
        brelse(b);
        uint64_t pg = pos / PAGE_SIZE;  /* a block lies within one page */
        if (to_cache && pg < ip->npages && ip->pages[pg])
            memcpy((char *)P2V(ip->pages[pg]) + pos % PAGE_SIZE, (const char *)buf + done, chunk);
        done += chunk;
    }
    if (off + done > ip->size)
        ip->size = off + done;
    touch(ip);
    inode_flush(ip);
    return done ? (long)done : err;
}

static int ext2_truncate(struct inode *ip, uint64_t size)
{
    if (fs->readonly)
        return -EROFS;
    if (size < ip->size) {
        uint32_t keep = (uint32_t)((size + fs->bsize - 1) / fs->bsize);
        free_from(ip, keep);
        cache_drop(ip, (size + PAGE_SIZE - 1) / PAGE_SIZE);
        uint64_t pg = size / PAGE_SIZE;
        if (size % PAGE_SIZE && pg < ip->npages && ip->pages[pg])
            memset((char *)P2V(ip->pages[pg]) + size % PAGE_SIZE, 0, PAGE_SIZE - size % PAGE_SIZE);
        /* zero the tail of the last block, so growing again reads zeros */
        if (size % fs->bsize) {
            uint32_t pb = bmap(ip, (uint32_t)(size / fs->bsize), 0);
            struct buf *b = pb ? bread(pb) : 0;
            if (b) {
                memset(b->data + size % fs->bsize, 0, fs->bsize - size % fs->bsize);
                bdirty(b);
                brelse(b);
            }
        }
    }
    ip->size = size;
    touch(ip);
    inode_flush(ip);
    return 0;
}

/* ---- directories ---- */

static uint32_t rec_need(uint32_t name_len)
{
    return (8 + name_len + 3) & ~3u;
}

static uint8_t ftype(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG:  return FT_REG;
    case S_IFDIR:  return FT_DIR;
    case S_IFCHR:  return FT_CHR;
    case 0060000:  return FT_BLK;
    case S_IFIFO:  return FT_FIFO;
    case S_IFSOCK: return FT_SOCK;
    case S_IFLNK:  return FT_LNK;
    }
    return FT_UNKNOWN;
}

/* walk the entries of dir: fn returns nonzero to stop; it may change the
   block (then it calls bdirty) */
typedef int (*dirent_fn)(struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev,
                         void *arg);

static int dir_walk(struct inode *dir, dirent_fn fn, void *arg)
{
    uint32_t nblocks = (uint32_t)(dir->size / fs->bsize);
    for (uint32_t lb = 0; lb < nblocks; lb++) {
        uint32_t pb = bmap(dir, lb, 0);
        if (!pb)
            continue;
        struct buf *b = bread(pb);
        if (!b)
            return -EIO;
        struct ext2_dirent *prev = 0;
        for (uint32_t off = 0; off + 8 <= fs->bsize;) {
            struct ext2_dirent *e = (struct ext2_dirent *)(b->data + off);
            if (e->rec_len < 8 || off + e->rec_len > fs->bsize)
                break;                  /* damaged: skip the rest of the block */
            int r = fn(b, e, prev, arg);
            if (r) {
                brelse(b);
                return r;
            }
            prev = e;
            off += e->rec_len;
        }
        brelse(b);
    }
    return 0;
}

struct find_arg {
    const char *name;
    size_t len;
    uint32_t ino;
    int remove;
};

static int find_fn(struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    struct find_arg *a = arg;
    if (!e->inode || e->name_len != a->len || memcmp(e->name, a->name, a->len) != 0)
        return 0;
    a->ino = e->inode;
    if (a->remove) {
        if (prev)
            prev->rec_len = (uint16_t)(prev->rec_len + e->rec_len);
        else
            e->inode = 0;
        bdirty(b);
    }
    return 1;
}

static uint32_t dir_find(struct inode *dir, const char *name, size_t len)
{
    struct find_arg a = { name, len, 0, 0 };
    dir_walk(dir, find_fn, &a);
    return a.ino;
}

static int dir_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    uint32_t ino = dir_find(dir, name, len);
    if (!ino)
        return -ENOENT;
    struct inode *ip = iget(ino);
    if (!ip)
        return -EIO;
    if ((ip->mode & S_IFMT) == S_IFDIR && !(len == 2 && name[0] == '.' && name[1] == '.'))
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
    *out = ip;
    return 0;
}

struct list_arg {
    uint64_t want, seen;
    char *name;
    size_t n;
    uint64_t ino;
    uint32_t mode;
    int found;
};

static int list_fn(struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)b;
    (void)prev;
    struct list_arg *a = arg;
    if (!e->inode)
        return 0;
    if ((e->name_len == 1 && e->name[0] == '.') ||
        (e->name_len == 2 && e->name[0] == '.' && e->name[1] == '.'))
        return 0;                       /* getdents adds those itself */
    if (a->seen++ != a->want)
        return 0;
    size_t k = e->name_len < a->n - 1 ? e->name_len : a->n - 1;
    memcpy(a->name, e->name, k);
    a->name[k] = 0;
    a->ino = e->inode;
    static const uint32_t modes[8] = { 0, S_IFREG, S_IFDIR, S_IFCHR, 0060000, S_IFIFO,
                                       S_IFSOCK, S_IFLNK };
    a->mode = fs->has_filetype && e->file_type < 8 ? modes[e->file_type] : 0;
    if (!a->mode) {
        struct inode *ip = iget(e->inode);
        a->mode = ip ? ip->mode : 0;
    }
    a->found = 1;
    return 1;
}

static int dir_list(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                    uint32_t *mode)
{
    struct list_arg a = { index, 0, name, n, 0, 0, 0 };
    dir_walk(dir, list_fn, &a);
    if (!a.found)
        return -1;
    *ino = a.ino;
    *mode = a.mode;
    return 0;
}

struct add_arg {
    const char *name;
    size_t len;
    uint32_t ino;
    uint8_t type;
    int done;
};

static void fill_entry(struct ext2_dirent *e, struct add_arg *a, uint16_t rec_len)
{
    e->inode = a->ino;
    e->rec_len = rec_len;
    e->name_len = (uint8_t)a->len;
    e->file_type = fs->has_filetype ? a->type : 0;
    memcpy(e->name, a->name, a->len);
}

static int add_fn(struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)prev;
    struct add_arg *a = arg;
    uint32_t need = rec_need((uint32_t)a->len);
    if (!e->inode && e->rec_len >= need) {
        fill_entry(e, a, e->rec_len);
        a->done = 1;
    } else if (e->inode) {
        uint32_t used = rec_need(e->name_len);
        if (e->rec_len >= used + need) {
            struct ext2_dirent *n = (struct ext2_dirent *)((uint8_t *)e + used);
            fill_entry(n, a, (uint16_t)(e->rec_len - used));
            e->rec_len = (uint16_t)used;
            a->done = 1;
        }
    }
    if (a->done)
        bdirty(b);
    return a->done;
}

static void dir_changed(struct inode *dir)
{
    info(dir)->raw.flags &= ~INDEX_FL;  /* we do not keep a hash tree up to date */
    touch(dir);
    inode_flush(dir);
}

static int dir_add(struct inode *dir, const char *name, size_t len, uint32_t ino, uint32_t mode)
{
    if (len > 255)
        return -ENAMETOOLONG;
    struct add_arg a = { name, len, ino, ftype(mode), 0 };
    int r = dir_walk(dir, add_fn, &a);
    if (r < 0)
        return r;
    if (!a.done) {
        /* a new block at the end */
        uint32_t lb = (uint32_t)(dir->size / fs->bsize);
        uint32_t pb = bmap(dir, lb, 1);
        if (!pb)
            return -ENOSPC;
        struct buf *b = bread(pb);
        if (!b)
            return -EIO;
        memset(b->data, 0, fs->bsize);
        fill_entry((struct ext2_dirent *)b->data, &a, (uint16_t)fs->bsize);
        bdirty(b);
        brelse(b);
        dir->size += fs->bsize;
    }
    dir_changed(dir);
    return 0;
}

static int dir_remove(struct inode *dir, const char *name, size_t len)
{
    struct find_arg a = { name, len, 0, 1 };
    dir_walk(dir, find_fn, &a);
    if (!a.ino)
        return -ENOENT;
    dir_changed(dir);
    return 0;
}

static int empty_fn(struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)b;
    (void)prev;
    (void)arg;
    if (!e->inode)
        return 0;
    if ((e->name_len == 1 && e->name[0] == '.') ||
        (e->name_len == 2 && e->name[0] == '.' && e->name[1] == '.'))
        return 0;
    return 1;
}

static int dir_empty(struct inode *dir)
{
    return dir_walk(dir, empty_fn, 0) == 0;
}

/* point ".." of dir at parent */
static int dotdot_fn(struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)prev;
    if (e->inode && e->name_len == 2 && e->name[0] == '.' && e->name[1] == '.') {
        e->inode = *(uint32_t *)arg;
        bdirty(b);
        return 1;
    }
    return 0;
}

/* ---- creating and removing ---- */

/* the inode's blocks and its number go back (nlink 0, no opens left) */
static void inode_delete(struct inode *ip)
{
    struct ext2_info *in = info(ip);
    if (in->deleted)
        return;
    in->deleted = 1;
    int isdir = (ip->mode & S_IFMT) == S_IFDIR;
    int fast_link = (ip->mode & S_IFMT) == S_IFLNK && ip->size < 60 &&
                    in->raw.blocks == (in->raw.file_acl ? fs->bsize / 512 : 0);
    if (!fast_link && (ip->mode & S_IFMT) != S_IFCHR && (ip->mode & S_IFMT) != 0060000)
        free_from(ip, 0);
    cache_drop(ip, 0);
    ip->size = 0;
    touch(ip);
    in->raw.dtime = (uint32_t)ip->mtime;
    inode_flush(ip);
    free_inode_bit(in->ino, isdir);
    if (in->ino < fs->icap)
        fs->icache[in->ino] = 0;
    /* the struct inode itself stays: a cwd or file may still point at it */
}

static void ext2_released(struct inode *ip)
{
    if (ip->nlink == 0)
        inode_delete(ip);
}

static void drop_link(struct inode *ip)
{
    if (ip->nlink)
        ip->nlink--;
    touch(ip);
    if (ip->nlink == 0 && ip->opens == 0)
        inode_delete(ip);
    else
        inode_flush(ip);
}

static int ext2_create(struct inode *dir, const char *name, size_t len, uint32_t mode,
                       uint32_t rdev, const char *link, struct inode **out)
{
    if (fs->readonly)
        return -EROFS;
    if (len > 255)
        return -ENAMETOOLONG;
    int isdir = (mode & S_IFMT) == S_IFDIR;
    uint32_t ino = alloc_inode(ino_group(info(dir)->ino), isdir);
    if (!ino)
        return -ENOSPC;
    /* a fresh on-disk inode */
    uint32_t blk, off;
    if (inode_loc(ino, &blk, &off) < 0)
        return -EIO;
    struct buf *b = bread(blk);
    if (!b)
        return -EIO;
    struct ext2_inode *r = (struct ext2_inode *)(b->data + off);
    uint32_t gen = r->generation + 1;
    memset(b->data + off, 0, fs->inode_size);
    r->mode = (uint16_t)mode;
    r->links = isdir ? 2 : 1;
    r->generation = gen;
    if (fs->inode_size > 128)
        *(uint16_t *)(b->data + off + 128) = 0;     /* i_extra_isize: none */
    uint32_t major = (rdev >> 8) & 0xFFF, minor = rdev & 0xFF;
    if ((mode & S_IFMT) == S_IFCHR || (mode & S_IFMT) == 0060000) {
        if (major < 256 && minor < 256)
            r->block[0] = (major << 8) | minor;
        else
            r->block[1] = (minor & 0xFF) | (major << 8);
    }
    bdirty(b);
    brelse(b);
    struct inode *ip = iget(ino);
    if (!ip)
        return -EIO;
    ip->rdev = rdev;
    touch(ip);
    int err = 0;
    if (isdir) {
        /* "." and ".." in the first block */
        uint32_t pb = bmap(ip, 0, 1);
        struct buf *db = pb ? bread(pb) : 0;
        if (!db) {
            err = -ENOSPC;
        } else {
            memset(db->data, 0, fs->bsize);
            struct ext2_dirent *d = (struct ext2_dirent *)db->data;
            d->inode = ino;
            d->rec_len = 12;
            d->name_len = 1;
            d->file_type = fs->has_filetype ? FT_DIR : 0;
            d->name[0] = '.';
            d = (struct ext2_dirent *)(db->data + 12);
            d->inode = info(dir)->ino;
            d->rec_len = (uint16_t)(fs->bsize - 12);
            d->name_len = 2;
            d->file_type = fs->has_filetype ? FT_DIR : 0;
            d->name[0] = d->name[1] = '.';
            bdirty(db);
            brelse(db);
            ip->size = fs->bsize;
            ip->parent = dir;
        }
    } else if (link) {
        size_t tl = strlen(link);
        if (tl < 60) {
            memcpy(info(ip)->raw.block, link, tl);
            ip->size = tl;
        } else if (tl < fs->bsize) {
            ip->size = 0;
            if (ext2_write(ip, 0, link, tl) != (long)tl)
                err = -ENOSPC;
        } else {
            err = -ENAMETOOLONG;
        }
        ip->link = kstrdup(link);
    }
    if (!err)
        err = dir_add(dir, name, len, ino, mode);
    if (err) {
        ip->nlink = 0;
        inode_delete(ip);
        return err;
    }
    if (isdir) {
        dir->nlink++;
        inode_flush(dir);
    }
    inode_flush(ip);
    dir_lookup(dir, name, len, out);    /* sets the name and parent */
    return 0;
}

static int ext2_unlink(struct inode *dir, const char *name, size_t len, int isdir)
{
    if (fs->readonly)
        return -EROFS;
    struct inode *ip;
    int r = dir_lookup(dir, name, len, &ip);
    if (r < 0)
        return r;
    if (isdir && !dir_empty(ip))
        return -ENOTEMPTY;
    r = dir_remove(dir, name, len);
    if (r < 0)
        return r;
    if (isdir) {
        ip->nlink = 0;
        if (dir->nlink > 2)
            dir->nlink--;
        inode_flush(dir);
        if (ip->opens == 0)
            inode_delete(ip);
        else
            inode_flush(ip);
    } else {
        drop_link(ip);
    }
    return 0;
}

static int ext2_link(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    if (fs->readonly)
        return -EROFS;
    if (ip->nlink >= 65000)
        return -EMLINK;
    int r = dir_add(dir, name, len, info(ip)->ino, ip->mode);
    if (r < 0)
        return r;
    ip->nlink++;
    touch(ip);
    inode_flush(ip);
    return 0;
}

static int ext2_rename(struct inode *odir, const char *oname, size_t olen, struct inode *ndir,
                       const char *nname, size_t nlen)
{
    if (fs->readonly)
        return -EROFS;
    struct inode *ip, *t;
    int r = dir_lookup(odir, oname, olen, &ip);
    if (r < 0)
        return r;
    int isdir = (ip->mode & S_IFMT) == S_IFDIR;
    if (dir_lookup(ndir, nname, nlen, &t) == 0) {
        if (t == ip)
            return 0;
        int tdir = (t->mode & S_IFMT) == S_IFDIR;
        if (isdir && !tdir)
            return -ENOTDIR;
        if (!isdir && tdir)
            return -EISDIR;
        if (tdir && !dir_empty(t))
            return -ENOTEMPTY;
        r = ext2_unlink(ndir, nname, nlen, tdir);
        if (r < 0)
            return r;
    }
    r = dir_add(ndir, nname, nlen, info(ip)->ino, ip->mode);
    if (r < 0)
        return r;
    dir_remove(odir, oname, olen);
    if (isdir && odir != ndir) {
        uint32_t pino = info(ndir)->ino;
        dir_walk(ip, dotdot_fn, &pino);
        odir->nlink--;
        ndir->nlink++;
        inode_flush(odir);
        inode_flush(ndir);
        ip->parent = ndir;
    }
    struct inode *again;
    dir_lookup(ndir, nname, nlen, &again);  /* the new name */
    touch(ip);
    inode_flush(ip);
    return 0;
}

static void ext2_changed(struct inode *ip)
{
    if (!fs->readonly)
        inode_flush(ip);
}

static struct fs_ops ext2_ops = {
    .create = ext2_create,
    .unlink = ext2_unlink,
    .link = ext2_link,
    .rename = ext2_rename,
    .read = ext2_read,
    .write = ext2_write,
    .truncate = ext2_truncate,
    .changed = ext2_changed,
    .released = ext2_released,
    .getpage = ext2_getpage,
    .writeback = ext2_writeback,
};

/* ---- mounting ---- */

static void sb_state(uint16_t state)
{
    if (fs->readonly)
        return;
    struct buf *b = bread(fs->sb_block);
    if (!b)
        return;
    *(uint16_t *)sb_field(b, 58) = state;
    if (state == 0)                     /* mounted: count it, stamp it */
        (*(uint16_t *)sb_field(b, 52))++;
    extern uint64_t boot_epoch;
    *(uint32_t *)sb_field(b, state ? 48 : 44) = (uint32_t)(boot_epoch + ticks / HZ);
    bdirty(b);
    brelse(b);
}

/* mount the block device's ext2 filesystem; its root inode in *root */
int ext2_mount(int readonly, struct inode **root)
{
    if (fs)
        return -EBUSY;
    if (!blk_present())
        return -ENXIO;
    uint8_t *sb = kmalloc(1024);
    if (!sb)
        return -ENOMEM;
    if (blk_rw(2, sb, 2, 0) < 0) {
        kfree(sb);
        return -EIO;
    }
    uint32_t magic = *(uint16_t *)(sb + 56);
    uint32_t log = *(uint32_t *)(sb + 24);
    uint32_t rev = *(uint32_t *)(sb + 76);
    uint32_t incompat = rev ? *(uint32_t *)(sb + 96) : 0;
    uint32_t ro_compat = rev ? *(uint32_t *)(sb + 100) : 0;
    if (magic != EXT2_MAGIC || log > 2) {
        kfree(sb);
        return -EINVAL;
    }
    if (incompat & ~INCOMPAT_FILETYPE) {
        kprintf("ext2: unsupported features %#x (journal, extents, 64bit...)\n",
                incompat & ~INCOMPAT_FILETYPE);
        kfree(sb);
        return -EINVAL;
    }
    struct ext2_fs *f = kzalloc(sizeof *f);
    if (!f) {
        kfree(sb);
        return -ENOMEM;
    }
    f->bsize = 1024u << log;
    f->inodes_count = *(uint32_t *)(sb + 0);
    f->blocks_count = *(uint32_t *)(sb + 4);
    f->first_data_block = *(uint32_t *)(sb + 20);
    f->bpg = *(uint32_t *)(sb + 32);
    f->ipg = *(uint32_t *)(sb + 40);
    f->inode_size = rev ? *(uint16_t *)(sb + 88) : 128;
    f->first_ino = rev ? *(uint32_t *)(sb + 84) : 11;
    f->has_filetype = (incompat & INCOMPAT_FILETYPE) != 0;
    f->readonly = readonly || blk_readonly() ||
                  (ro_compat & ~(RO_SPARSE_SUPER | RO_LARGE_FILE | RO_BTREE_DIR));
    kfree(sb);
    if (f->bpg == 0 || f->ipg == 0 || f->inode_size < 128 || f->inode_size > f->bsize) {
        kfree(f);
        return -EINVAL;
    }
    f->ngroups = (f->blocks_count - f->first_data_block + f->bpg - 1) / f->bpg;
    f->sb_block = f->bsize == 1024 ? 1 : 0;
    f->sb_off = f->bsize == 1024 ? 0 : 1024;
    f->gdt_block = f->first_data_block + 1;
    f->dev = 0xFE00;                    /* 254:0, /dev/vda */
    int r = bcache_init(f->bsize);
    if (r < 0) {
        kfree(f);
        return r;
    }
    fs = f;
    struct inode *ip = iget(ROOT_INO);
    if (!ip || (ip->mode & S_IFMT) != S_IFDIR) {
        fs = 0;
        kfree(f);
        return -EINVAL;
    }
    f->root = ip;
    sb_state(0);
    bsync();
    if (f->readonly && (ro_compat & ~(RO_SPARSE_SUPER | RO_LARGE_FILE | RO_BTREE_DIR)))
        kprintf("ext2: read-only (features %#x)\n", ro_compat);
    *root = ip;
    return 0;
}

int ext2_umount(int force)
{
    if (!fs)
        return -EINVAL;
    if (!force) {
        for (uint32_t i = 0; i < fs->icap; i++)
            if (fs->icache[i] && fs->icache[i]->opens)
                return -EBUSY;
        for (int i = 0; i < NPROC; i++)
            if (procs[i].state != P_UNUSED && ((procs[i].cwd && procs[i].cwd->sb == fs) ||
                                               (procs[i].root && procs[i].root->sb == fs)))
                return -EBUSY;
    }
    sb_state(1);
    int r = bsync();
    for (uint32_t i = 0; i < fs->icap; i++)
        if (fs->icache[i])
            cache_drop(fs->icache[i], 0);
    fs = 0;                             /* its inodes stay allocated: files may point at them */
    return r;
}

int ext2_statfs(uint64_t *bsize, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                uint64_t *ffree)
{
    if (!fs)
        return -EINVAL;
    struct buf *b = bread(fs->sb_block);
    if (!b)
        return -EIO;
    *bsize = fs->bsize;
    *blocks = fs->blocks_count;
    *bfree = *(uint32_t *)sb_field(b, 12);
    *files = fs->inodes_count;
    *ffree = *(uint32_t *)sb_field(b, 16);
    brelse(b);
    return 0;
}

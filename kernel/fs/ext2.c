/* Rainyday: ext2, ext3 and ext4, read and write. Blocks come through the
   block cache; inodes are read into a cache of struct inode the first time
   they are found and written back whenever they change.
   ext4: extent trees (new files get them), 64-bit group descriptors (for
   filesystems below 2^32 blocks), flex_bg, uninitialised groups, and
   metadata checksums (crc32c; crc16 for the older gdt_csum). A journal is
   left alone: we write in place, as ext2 does, so a journal that needs
   recovery makes the mount read-only.
   Directories are the linear kind (a dir_index tree is dropped when we
   change a directory, as old kernels did). Unsupported incompatible
   features refuse the mount; unknown read-only-compatible ones make it
   read-only. Each mounted filesystem is a struct ext2_fs on its own
   block device; a device mounted twice shares its instance. */
#include <stdint.h>
#include "../lib/crc32c.h"
#include "../endian.h"
#include "../fs.h"
#include "../memcg.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../kprintf.h"
#include "../lib/string.h"
#include "../dev/blk.h"
#include "../mm.h"

#define EXT2_MAGIC 0xEF53
#define ROOT_INO   2

#define COMPAT_JOURNAL    0x0004
#define INCOMPAT_FILETYPE 0x0002
#define INCOMPAT_RECOVER  0x0004        /* the journal needs replaying */
#define INCOMPAT_EXTENTS  0x0040
#define INCOMPAT_64BIT    0x0080
#define INCOMPAT_FLEX_BG  0x0200
#define INCOMPAT_CSUM_SEED 0x2000
#define INCOMPAT_KNOWN    (INCOMPAT_FILETYPE | INCOMPAT_RECOVER | INCOMPAT_EXTENTS | \
                           INCOMPAT_64BIT | INCOMPAT_FLEX_BG | INCOMPAT_CSUM_SEED)
#define RO_SPARSE_SUPER   0x0001
#define RO_LARGE_FILE     0x0002
#define RO_BTREE_DIR      0x0004
#define RO_HUGE_FILE      0x0008
#define RO_GDT_CSUM       0x0010
#define RO_DIR_NLINK      0x0020
#define RO_EXTRA_ISIZE    0x0040
#define RO_METADATA_CSUM  0x0400
#define RO_KNOWN          (RO_SPARSE_SUPER | RO_LARGE_FILE | RO_BTREE_DIR | RO_HUGE_FILE | \
                           RO_GDT_CSUM | RO_DIR_NLINK | RO_EXTRA_ISIZE | RO_METADATA_CSUM)
#define INDEX_FL          0x00001000
#define EXTENTS_FL        0x00080000

/* group descriptor flags */
#define BG_INODE_UNINIT   0x0001
#define BG_BLOCK_UNINIT   0x0002

#define FT_UNKNOWN 0
#define FT_REG     1
#define FT_DIR     2
#define FT_CHR     3
#define FT_BLK     4
#define FT_FIFO    5
#define FT_SOCK    6
#define FT_LNK     7

/* What the disk holds is little-endian (dle16, dle32), whichever the CPU is:
   ld32(field) is its value, field = dsk32(value) sets it. Built with
   -DDISK_CHECK they are types of their own, and a use of a field without
   these does not compile (make check-units does). A cached inode (raw) is
   in the CPU's order, but for its blocks and osd2. */
#ifdef DISK_CHECK
typedef struct { uint16_t v; } dle16;
typedef struct { uint32_t v; } dle32;
static inline uint16_t ld16(dle16 f) { return to_le16(f.v); }
static inline uint32_t ld32(dle32 f) { return to_le32(f.v); }
static inline dle16 dsk16(uint32_t v) { return (dle16){ to_le16((uint16_t)v) }; }
static inline dle32 dsk32(uint32_t v) { return (dle32){ to_le32(v) }; }
#else
typedef uint16_t dle16;
typedef uint32_t dle32;
#define ld16(f)  to_le16(f)
#define ld32(f)  to_le32(f)
#define dsk16(v) to_le16((uint16_t)(v))
#define dsk32(v) to_le32(v)
#endif

struct ext2_inode {
    uint16_t mode, uid;
    uint32_t size, atime, ctime, mtime, dtime;
    uint16_t gid, links;
    uint32_t blocks, flags, osd1;
    dle32 block[15];                    /* (as on the disk: also an extent tree's root, or a link's text) */
    uint32_t generation, file_acl, size_high, faddr;
    uint8_t osd2[12];
};
_Static_assert(sizeof(struct ext2_inode) == 128, "ext2 inode");

/* the first 32 bytes of a group descriptor; ext4's 64-byte ones add the
   high halves (zero below 2^32 blocks) and the bitmap checksums' */
struct ext2_gd {
    dle32 block_bitmap, inode_bitmap, inode_table;
    dle16 free_blocks, free_inodes, used_dirs, flags;
    dle32 exclude_bitmap;
    dle16 block_csum, inode_csum, itable_unused, checksum;
};
_Static_assert(sizeof(struct ext2_gd) == 32, "ext2 group descriptor");

/* extent trees: a header, then leaves (extents) or index entries */
struct ext_hdr {
    dle16 magic, entries, max, depth;
    dle32 generation;
};
struct ext_leaf {
    dle32 block;                     /* first file block */
    dle16 len;                       /* > 32768: preallocated, reads as zeros */
    dle16 start_hi;
    dle32 start_lo;
};
struct ext_idx {
    dle32 block;                     /* first file block below it */
    dle32 leaf_lo;
    dle16 leaf_hi, unused;
};
_Static_assert(sizeof(struct ext_hdr) == 12 && sizeof(struct ext_leaf) == 12 &&
               sizeof(struct ext_idx) == 12, "ext4 extents");
#define EXT_MAGIC 0xF30A
#define EXT_INIT_MAX 32768              /* longest initialised extent */
#define EXT_MAX_DEPTH 5

struct ext2_dirent {
    dle32 inode;
    dle16 rec_len;
    uint8_t name_len, file_type;
    char name[];
};

/* a lock whose holder may sleep (every read and write of a block may), and
   take it again */
struct elock {
    struct proc *holder;
    int depth, waiting;
};

static void elock(struct elock *l)
{
    while (l->holder && l->holder != current) {
        l->waiting++;
        sleep_nointr(l);
        l->waiting--;
    }
    l->holder = current;
    l->depth++;
}

static void eunlock(struct elock *l)
{
    if (--l->depth == 0) {
        l->holder = 0;
        if (l->waiting)
            wakeup(l);
    }
}

struct ext2_fs {
    uint32_t bsize, ipg, bpg, ngroups, inode_size, first_data_block, first_ino;
    uint32_t blocks_count, inodes_count;
    uint32_t sb_block, sb_off;          /* where the superblock lives in the cache */
    uint32_t gdt_block, desc_size, reserved_gdt;
    uint32_t meta_end;                  /* past the superblock and descriptors: data from here */
    uint32_t itable_blocks;             /* a group's inode table */
    int complained;                     /* a damaged structure was logged */
    int unread;                         /* a block could not be read since this was cleared: see no_space */
    int has_filetype, readonly, was_unclean;
    uint16_t mount_state;               /* s_state as found (Linux's s_mount_state): written back at unmount */
    const char *ro_why;                 /* why it may not be made writable (0: it may) */
    int extents, csum, gdt_csum, sparse, huge_file;
    uint32_t seed;                      /* metadata_csum: crc32c of the uuid (or stored) */
    uint8_t uuid[16];
    uint32_t dev;
    struct blkdev *bdev;                /* the device it is on */
    const char *kind;                   /* ext2, ext3 or ext4, by its features */
    int gone;                           /* unmounted: its inodes stay (open files), I/O fails */
    struct inode *root;
    struct inode **icache;              /* by inode number, grown on demand */
    uint32_t icap;
    struct zone { uint32_t lo, hi; } *zones;    /* the system zone: [lo, hi), sorted, apart */
    uint32_t nzones;
    struct elock alloc;                 /* the bitmaps and the descriptors' counts: one allocation at a time */
    /* Freed blocks are not handed out again till what let them go is on
       the disk (we write in place, with no journal: a block of a truncated
       file's given to another, written before the truncated inode, left
       that file with the other's bytes after a power cut; cuttest.sh), and
       with -o discard (0222) only then told to the disk (as Linux tells
       them after the journal's commit; else a file pointed at blocks the
       disk had dropped). Gathered in the run [dstart, dstart + dlen) under
       alloc, queued (dq) when it breaks; discard_commit, when no truncate,
       delete or punch is half way (dops), writes the disk's dirty blocks,
       flushes its cache, tells the queue (-o discard) and frees it for use
       (dfly meanwhile). Committed at fsync, sync, FITRIM, umount, when the
       queue is long, and when only queued blocks are left (alloc_block;
       if a commit cannot be had then, queued blocks are taken all the
       same: a full disk never says ENOSPC with room on it). A full queue
       lets the next runs go unguarded. */
    int discard;
    uint32_t dstart, dlen;
#define DQ 256
    struct drun { uint32_t start, len; } dq[DQ], dfly[DQ];
    int dqn, dflyn, dops;
    uint32_t dqblocks;
    struct elock renames;               /* renames between directories (dirs_lock) */
};

/* what struct inode->fsdata holds */
struct ext2_info {
    struct ext2_inode raw;
    uint32_t ino;
    int deleted;
    int gone;                           /* and its number free, perhaps another's: nothing more written there */
    int bad;                            /* damaged on the disk: its operations fail */
    struct elock lock;                  /* the file's block map, or the directory's entries (ilock) */
    uint64_t ncached;                   /* its pages in the page cache */
    int used;                           /* its cached pages found again since the reclaim's hand passed (ext2_reclaim) */
    uint64_t given, given_end;          /* pages [given, given_end) of it were handed out by getpage: a mapping may
                                           have written them. The others are read()'s, the same as their blocks */
};

static struct fs_ops ext2_ops;

static struct ext2_info *info(struct inode *ip);

/* A file's block map is one caller's at a time: reading or writing a
   block sleeps (the big lock dropped), and a truncate or punch meanwhile
   would free the block that was looked up, for another file to take: a
   write would land in that file, a read return its bytes. Read, write,
   truncate, punch, getpage and writeback hold the inode's lock (taken
   again by its holder: punch writes back, getpage reads).
   A directory's entries the same: looking up, listing, making, linking,
   removing and renaming hold the directory's, so that two cannot both
   add the block after a full one, or make the same name; removing a
   directory holds its own too (nothing is made in it meanwhile). The
   order: a directory before what is in it (dirs_lock for two). */
static void ilock(struct inode *ip) { elock(&info(ip)->lock); }
static void iunlock(struct inode *ip) { eunlock(&info(ip)->lock); }

/* ---- checks: what a hostile image may hold ----
   Everything read from the disk is a claim. These functions hold the
   rules a structure must keep before any of it is used as an index, a
   length or a block number; nothing here changes the filesystem. A
   failed check fails the mount (EUCLEAN, Linux's EFSCORRUPTED) or the
   operation, and marks the inode bad; the first one is logged. */

/* the superblock's numbers, before anything else is read (0: sane) */
static const char *sb_check(const struct ext2_fs *f, uint64_t sectors)
{
    uint32_t bs = f->bsize;
    if (f->inode_size < 128 || f->inode_size > bs || (f->inode_size & (f->inode_size - 1)))
        return "inode size";
    if (f->bpg == 0 || f->bpg > bs * 8)
        return "blocks per group";
    if (f->ipg < bs / f->inode_size || f->ipg > bs * 8)
        return "inodes per group";
    if (f->first_data_block != (bs == 1024 ? 1u : 0u))
        return "first data block";
    if (f->blocks_count <= f->first_data_block ||
        (uint64_t)f->blocks_count * (bs / 512) > sectors)
        return "block count";
    if (f->desc_size < 32 || f->desc_size > bs || (f->desc_size & (f->desc_size - 1)))
        return "descriptor size";
    if (f->reserved_gdt > bs / 4)
        return "reserved descriptor blocks";
    uint64_t ngroups = ((uint64_t)f->blocks_count - f->first_data_block + f->bpg - 1) / f->bpg;
    if (f->inodes_count < ROOT_INO || f->inodes_count > ngroups * f->ipg)
        return "inode count";
    if (f->first_ino < 11)
        return "first inode";
    /* the superblock and descriptors fit in group 0; the inode tables in the disk */
    uint64_t gdt = (ngroups * f->desc_size + bs - 1) / bs;
    uint64_t group0 = f->blocks_count - f->first_data_block < f->bpg ?
                      f->blocks_count - f->first_data_block : f->bpg;
    if (1 + gdt + f->reserved_gdt > group0)
        return "descriptor blocks";
    uint64_t itable = ((uint64_t)f->ipg * f->inode_size + bs - 1) / bs;
    if (ngroups * itable > f->blocks_count)
        return "inode tables";
    return 0;
}

/* a block the filesystem may hold data, a tree node or a bitmap in:
   inside it, and not the superblock's or the descriptors' */
static int block_ok(const struct ext2_fs *fs, uint64_t b)
{
    return b >= fs->meta_end && b < fs->blocks_count;
}

/* the system zone (ext4's block_validity): every group's superblock and
   descriptor copies, bitmaps and inode table, built at mount. A file's
   block there (a data block, a tree node, an indirect or xattr block) is
   damage: written through the file, it would rewrite inodes or bitmaps
   (another file made set-uid, blocks handed out twice). 1: [b, b+n)
   touches it */
static int in_zone(const struct ext2_fs *fs, uint64_t b, uint64_t n)
{
    uint32_t lo = 0, hi = fs->nzones;   /* the first zone ending past b */
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (fs->zones[mid].hi <= b)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < fs->nzones && fs->zones[lo].lo < b + n;
}

/* a block a file may name: inside the disk, outside the system zone */
static int data_ok(const struct ext2_fs *fs, uint64_t b)
{
    return block_ok(fs, b) && !in_zone(fs, b, 1);
}

/* group descriptor gd: its bitmaps and inode table inside the disk */
static int gd_check(const struct ext2_fs *fs, const struct ext2_gd *gd)
{
    const uint8_t *d = (const uint8_t *)gd;
    if (fs->desc_size >= 0x2C && (ld32(*(const dle32 *)(d + 0x20)) || ld32(*(const dle32 *)(d + 0x24)) ||
                                  *(const uint32_t *)(d + 0x28)))
        return 0;                       /* high halves: at or past 2^32 blocks */
    return block_ok(fs, ld32(gd->block_bitmap)) && block_ok(fs, ld32(gd->inode_bitmap)) &&
           block_ok(fs, ld32(gd->inode_table)) &&
           (uint64_t)ld32(gd->inode_table) + fs->itable_blocks <= fs->blocks_count;
}

/* an inode number a directory entry may name */
static int ino_ok(const struct ext2_fs *fs, uint32_t ino)
{
    return ino == ROOT_INO || (ino >= fs->first_ino && ino <= fs->inodes_count);
}

/* the entry at off in a directory block whose entries end at end */
static int dirent_ok(const struct ext2_fs *fs, const struct ext2_dirent *e, uint32_t off, uint32_t end)
{
    if (end - off < 12)
        return 0;
    return ld16(e->rec_len) >= 12 && !(ld16(e->rec_len) & 3) && ld16(e->rec_len) <= end - off &&
           e->name_len + 8u <= ld16(e->rec_len) && (ld32(e->inode) == 0 || ino_ok(fs, ld32(e->inode)));
}

/* an extent node's header: cap entries fit where it lies (4 in the
   inode, (bsize - 12) / 12 in a block) */
static int ext_hdr_ok(const struct ext_hdr *h, uint32_t cap)
{
    return ld16(h->magic) == EXT_MAGIC && ld16(h->max) >= 1 && ld16(h->max) <= cap && ld16(h->entries) <= ld16(h->max) &&
           ld16(h->depth) <= EXT_MAX_DEPTH;
}

/* a whole extent node at depth (-1: the root, any depth): its header,
   its keys in order, and the blocks it names inside the disk */
static int ext_node_ok(const struct ext2_fs *fs, const struct ext_hdr *h, uint32_t cap, int depth)
{
    if (!ext_hdr_ok(h, cap) || (depth >= 0 && ld16(h->depth) != depth))
        return 0;
    for (uint32_t i = 0; i < ld16(h->entries); i++) {
        if (ld16(h->depth)) {
            const struct ext_idx *x = (const struct ext_idx *)(h + 1) + i;
            if (ld16(x->leaf_hi) || !data_ok(fs, ld32(x->leaf_lo)) || (i && ld32(x->block) <= ld32(x[-1].block)))
                return 0;
        } else {
            const struct ext_leaf *e = (const struct ext_leaf *)(h + 1) + i;
            uint32_t len = ld16(e->len) > EXT_INIT_MAX ? ld16(e->len) - EXT_INIT_MAX : ld16(e->len);
            if (ld16(e->start_hi) || len == 0 || !block_ok(fs, ld32(e->start_lo)) ||
                (uint64_t)ld32(e->start_lo) + len > fs->blocks_count || in_zone(fs, ld32(e->start_lo), len) ||
                (uint64_t)ld32(e->block) + len > 0x100000000ull || (i && ld32(e->block) <= ld32(e[-1].block)))
                return 0;
        }
    }
    return 1;
}

/* an inode as read from its table, before it is used */
static int raw_inode_ok(const struct ext2_fs *fs, const struct ext2_inode *r)
{
    uint32_t type = r->mode & S_IFMT;
    if (type != S_IFREG && type != S_IFDIR && type != S_IFLNK && type != S_IFCHR &&
        type != 0060000 && type != S_IFIFO && type != S_IFSOCK)
        return 0;
    if (r->links == 0)
        return 0;                       /* a free inode a directory still names */
    if (r->file_acl && !data_ok(fs, r->file_acl))
        return 0;
    int fast_link = type == S_IFLNK && r->size < 60 &&
                    r->blocks == (r->file_acl ? fs->bsize / 512 : 0);
    if ((r->flags & EXTENTS_FL) && (type == S_IFREG || type == S_IFDIR || (type == S_IFLNK && !fast_link)))
        return ext_node_ok(fs, (const struct ext_hdr *)r->block, 4, -1);
    if (!(r->flags & EXTENTS_FL) && (type == S_IFREG || type == S_IFDIR || (type == S_IFLNK && !fast_link)))
        for (int i = 0; i < 15; i++)
            if (ld32(r->block[i]) && !data_ok(fs, ld32(r->block[i])))
                return 0;
    return 1;
}

/* a damaged structure: logged the first time; -EUCLEAN */
static int corrupt(struct ext2_fs *fs, uint32_t ino, const char *what)
{
    if (!fs->complained) {
        fs->complained = 1;
        if (ino)
            kprintf("%s: damaged %s (inode %u): refused\n", fs->kind, what, ino);
        else
            kprintf("%s: damaged %s: refused\n", fs->kind, what);
    }
    return -EUCLEAN;
}

/* ---- checksums ---- */

static uint32_t crc32c_u32(uint32_t crc, uint32_t v)
{
    v = to_le32(v);
    return crc32c(crc, &v, 4);
}

/* crc16 (ANSI, reflected), for gdt_csum filesystems */
static uint16_t crc16(uint16_t crc, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

/* ---- blocks, groups, the superblock ---- */

static uint8_t *sb_field(struct ext2_fs *fs, struct buf *b, uint32_t off)
{
    return b->data + fs->sb_off + off;
}

/* the superblock changed: its checksum, then dirty */
static void sb_dirty(struct ext2_fs *fs, struct buf *b)
{
    if (fs->csum)
        *(dle32 *)sb_field(fs, b, 0x3FC) = dsk32(crc32c(0xFFFFFFFFu, sb_field(fs, b, 0), 0x3FC));
    bdirty(b);
}

/* a block of the filesystem, through the cache; a failure noted */
static struct buf *fsread(struct ext2_fs *fs, uint32_t blk)
{
    struct buf *b = bread(fs->bdev, blk);
    if (!b)
        fs->unread = 1;
    return b;
}

/* a block to be written whole, zeros for now; a failure noted */
static struct buf *fszero(struct ext2_fs *fs, uint32_t blk)
{
    struct buf *b = bget_zero(fs->bdev, blk);
    if (!b)
        fs->unread = 1;
    return b;
}

/* why an allocation gave nothing: the disk full, or not to be read (pulled
   out). fs->unread cleared before it (a sleeper between may set or clear it:
   the other error then, no more) */
static int no_space(const struct ext2_fs *fs)
{
    return fs->unread ? -EIO : -ENOSPC;
}

/* adjust the free counts kept in the superblock */
static void sb_add(struct ext2_fs *fs, int dblocks, int dinodes)
{
    struct buf *b = fsread(fs, fs->sb_block);
    if (!b)
        return;
    *(dle32 *)sb_field(fs, b, 12) = dsk32(ld32(*(dle32 *)sb_field(fs, b, 12)) + (uint32_t)dblocks);
    *(dle32 *)sb_field(fs, b, 16) = dsk32(ld32(*(dle32 *)sb_field(fs, b, 16)) + (uint32_t)dinodes);
    sb_dirty(fs, b);
    brelse(b);
}

/* group g's descriptor, checked (each time: its block is shared) */
static struct buf *gd_get(struct ext2_fs *fs, uint32_t g, struct ext2_gd **gd)
{
    uint32_t per = fs->bsize / fs->desc_size;
    if (g >= fs->ngroups)
        return 0;
    struct buf *b = fsread(fs, fs->gdt_block + g / per);
    if (!b)
        return 0;
    *gd = (struct ext2_gd *)(b->data + (g % per) * fs->desc_size);
    if (!gd_check(fs, *gd)) {
        brelse(b);
        corrupt(fs, 0, "group descriptor");
        return 0;
    }
    return b;
}

/* a group descriptor changed: its checksum, then dirty its block */
static void gd_dirty(struct ext2_fs *fs, struct buf *gb, uint32_t g, struct ext2_gd *gd)
{
    uint8_t *d = (uint8_t *)gd;
    if (fs->csum) {
        uint32_t c = crc32c_u32(fs->seed, g);
        c = crc32c(c, d, 0x1E);
        c = crc32c(c, "\0", 2);
        if (fs->desc_size > 0x20)
            c = crc32c(c, d + 0x20, fs->desc_size - 0x20);
        gd->checksum = dsk16(c);
    } else if (fs->gdt_csum) {
        uint16_t c = crc16(0xFFFF, fs->uuid, 16);
        uint32_t lg = to_le32(g);
        c = crc16(c, &lg, 4);
        c = crc16(c, d, 0x1E);
        if (fs->desc_size > 0x20)
            c = crc16(c, d + 0x20, fs->desc_size - 0x20);
        gd->checksum = dsk16(c);
    }
    bdirty(gb);
}

/* a bitmap changed: its checksum goes in the group descriptor */
static void bitmap_csum(struct ext2_fs *fs, struct ext2_gd *gd, struct buf *bm, int inodes)
{
    if (!fs->csum)
        return;
    uint32_t c = crc32c(fs->seed, bm->data, (inodes ? fs->ipg : fs->bpg) / 8);
    uint8_t *d = (uint8_t *)gd;
    if (inodes) {
        gd->inode_csum = dsk16(c);
        if (fs->desc_size >= 0x3C)
            *(dle16 *)(d + 0x3A) = dsk16(c >> 16);
    } else {
        gd->block_csum = dsk16(c);
        if (fs->desc_size >= 0x3A)
            *(dle16 *)(d + 0x38) = dsk16(c >> 16);
    }
}

/* does group g hold a copy of the superblock and descriptors? */
static int has_super(struct ext2_fs *fs, uint32_t g)
{
    if (!fs->sparse || g <= 1)
        return 1;
    for (uint32_t base = 3; base <= 7; base += 2) {
        uint64_t p = base;
        while (p < g)
            p *= base;
        if (p == g)
            return 1;
    }
    return 0;
}

static uint32_t group_blocks(struct ext2_fs *fs, uint32_t g)
{
    if (g == fs->ngroups - 1)
        return fs->blocks_count - fs->first_data_block - g * fs->bpg;
    return fs->bpg;
}

/* a group whose block bitmap was never written (BLOCK_UNINIT): build it:
   the superblock copy and descriptors, the group's own bitmaps and inode
   table when they lie in it, and the bits past the group's end */
static struct buf *init_block_bitmap(struct ext2_fs *fs, uint32_t g, struct ext2_gd *gd)
{
    struct buf *bm = fszero(fs, ld32(gd->block_bitmap));
    if (!bm)
        return 0;
    uint32_t first = fs->first_data_block + g * fs->bpg, n = group_blocks(fs, g);
    if (has_super(fs, g)) {
        uint32_t gdt = (fs->ngroups * fs->desc_size + fs->bsize - 1) / fs->bsize;
        for (uint32_t i = 0; i < 1 + gdt + fs->reserved_gdt; i++)
            bm->data[i / 8] |= (uint8_t)(1 << (i % 8));
    }
    uint32_t itable = (fs->ipg * fs->inode_size + fs->bsize - 1) / fs->bsize;
    uint32_t own[2] = { ld32(gd->block_bitmap), ld32(gd->inode_bitmap) };
    for (int k = 0; k < 2; k++)
        if (own[k] >= first && own[k] - first < n)
            bm->data[(own[k] - first) / 8] |= (uint8_t)(1 << ((own[k] - first) % 8));
    for (uint32_t i = 0; i < itable; i++) {
        uint32_t b = ld32(gd->inode_table) + i;
        if (b >= first && b - first < n)
            bm->data[(b - first) / 8] |= (uint8_t)(1 << ((b - first) % 8));
    }
    for (uint32_t bit = n; bit < fs->bsize * 8; bit++)
        bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
    gd->flags = dsk16(ld16(gd->flags) & (uint16_t)~BG_BLOCK_UNINIT);
    return bm;
}

/* the run being gathered into the queue (full: let go; FITRIM finds it) */
static void dq_push_held(struct ext2_fs *fs, uint32_t start, uint32_t len)
{
    if (!len || fs->dqn >= DQ)
        return;
    fs->dq[fs->dqn].start = start;
    fs->dq[fs->dqn].len = len;
    fs->dqn++;
    fs->dqblocks += len;
}

static void discard_close_held(struct ext2_fs *fs)
{
    dq_push_held(fs, fs->dstart, fs->dlen);
    fs->dlen = 0;
}

/* blk freed: into the run, or the run queued and a new one begun */
static void discard_add_held(struct ext2_fs *fs, uint32_t blk)
{
    if (fs->dlen && blk == fs->dstart + fs->dlen && fs->dlen < 65536)
        fs->dlen++;
    else if (fs->dlen && blk + 1 == fs->dstart && fs->dlen < 65536)
        fs->dstart--, fs->dlen++;
    else {
        discard_close_held(fs);
        fs->dstart = blk;
        fs->dlen = 1;
    }
}

/* run r without blk (inside it): split in two; the second half queued (or let go) */
static void run_cut(struct ext2_fs *fs, uint32_t *start, uint32_t *len, uint32_t blk)
{
    uint32_t s0 = *start, e0 = *start + *len;
    *len = blk - s0;
    if (blk + 1 < e0)
        dq_push_held(fs, blk + 1, e0 - blk - 1);
    (void)start;
}

/* blk handed out again: out of the run and the queue (it has a new owner) */
static void discard_unqueue_held(struct ext2_fs *fs, uint32_t blk)
{
    if (fs->dlen && blk >= fs->dstart && blk - fs->dstart < fs->dlen) {
        uint32_t st = fs->dstart, ln = fs->dlen;
        fs->dlen = 0;
        run_cut(fs, &st, &ln, blk);
        dq_push_held(fs, st, ln);
    }
    for (int i = 0; i < fs->dqn; i++) {
        struct drun *r = &fs->dq[i];
        if (blk < r->start || blk - r->start >= r->len)
            continue;
        fs->dqblocks -= r->len;
        uint32_t st = r->start, ln = r->len;
        *r = fs->dq[--fs->dqn];         /* (out; its two halves back in) */
        run_cut(fs, &st, &ln, blk);
        dq_push_held(fs, st, ln);
        return;
    }
}

/* being told right now: not to be handed out till it is done */
static int discard_flying_held(const struct ext2_fs *fs, uint32_t blk)
{
    for (int i = 0; i < fs->dflyn; i++)
        if (blk >= fs->dfly[i].start && blk - fs->dfly[i].start < fs->dfly[i].len)
            return 1;
    return 0;
}

/* queued, or in the run: let go of, but not yet on the disk as such.
   0, or how many blocks from blk on are (to the end of its run) */
static uint32_t discard_pending_held(const struct ext2_fs *fs, uint32_t blk)
{
    if (fs->dlen && blk >= fs->dstart && blk - fs->dstart < fs->dlen)
        return fs->dstart + fs->dlen - blk;
    for (int i = 0; i < fs->dqn; i++)
        if (blk >= fs->dq[i].start && blk - fs->dq[i].start < fs->dq[i].len)
            return fs->dq[i].start + fs->dq[i].len - blk;
    return 0;
}

/* the queue told, once the blocks that let it go are on the disk */
static void discard_commit(struct ext2_fs *fs)
{
    if (!fs->dqn && !fs->dlen)
        return;
    elock(&fs->alloc);
    if (fs->dops || fs->dflyn) {        /* (one half way: its inode not yet written; or a commit under way) */
        eunlock(&fs->alloc);
        return;
    }
    discard_close_held(fs);
    int n = fs->dqn;
    memcpy(fs->dfly, fs->dq, (size_t)n * sizeof fs->dq[0]);
    fs->dflyn = n;
    fs->dqn = 0;
    fs->dqblocks = 0;
    eunlock(&fs->alloc);
    if (!n)
        return;
    struct blkdev *d = fs->bdev->disk;
    int ok = bsync_dev(fs->bdev) == 0;
    if (ok && d->flush) {
        d->unflushed = 0;
        if (d->flush(d) < 0) {
            d->unflushed = 1;
            ok = 0;
        }
    }
    uint64_t spb = fs->bsize / 512;
    for (int i = 0; ok && fs->discard && i < n; i++)    /* (not written: not told; FITRIM later) */
        if (blk_discard(fs->bdev, fs->dfly[i].start * spb, fs->dfly[i].len * spb) == -EOPNOTSUPP)
            fs->discard = 0;
    elock(&fs->alloc);
    fs->dflyn = 0;
    eunlock(&fs->alloc);
}

/* a truncate, delete or punch: begun (its blocks queued, not told, till it ends) */
static void discard_op_begin(struct ext2_fs *fs)
{
    elock(&fs->alloc);
    fs->dops++;
    eunlock(&fs->alloc);
}

static void inode_flush(struct inode *ip);

/* ... and ended: its inode written into its block first; a long queue committed */
static void discard_op_end(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    inode_flush(ip);
    elock(&fs->alloc);
    fs->dops--;
    int want = fs->dqn >= DQ / 2 || fs->dqblocks >= 8192;
    eunlock(&fs->alloc);
    if (want)
        discard_commit(fs);
}

/* a free block, preferring goal itself, then the blocks after it in its
   group, then the other groups */
static uint32_t discard_pending_held(const struct ext2_fs *fs, uint32_t blk);

static uint32_t alloc_block_held(struct ext2_fs *fs, uint32_t goal, int strict)
{
    if (goal < fs->first_data_block || goal >= fs->blocks_count)
        goal = fs->first_data_block;
    uint32_t goal_group = (goal - fs->first_data_block) / fs->bpg;
    uint32_t goal_bit = (goal - fs->first_data_block) % fs->bpg;
    for (uint32_t i = 0; i < fs->ngroups; i++) {
        uint32_t g = (goal_group + i) % fs->ngroups;
        struct ext2_gd *gd;
        struct buf *gb = gd_get(fs, g, &gd);
        if (!gb)
            return 0;
        if (ld16(gd->free_blocks) == 0) {
            brelse(gb);
            continue;
        }
        int fresh = (ld16(gd->flags) & BG_BLOCK_UNINIT) != 0;
        struct buf *bm = fresh ? init_block_bitmap(fs, g, gd) : fsread(fs, ld32(gd->block_bitmap));
        if (!bm) {
            brelse(gb);
            return 0;
        }
        uint32_t n = group_blocks(fs, g);
        uint32_t start = i == 0 ? goal_bit : 0;     /* the goal's group: from the goal */
        for (uint32_t k = 0; k < n; k++) {
            uint32_t bit = (start + k) % n;
            if (bm->data[bit / 8] & (1 << (bit % 8)) ||
                !data_ok(fs, fs->first_data_block + g * fs->bpg + bit))
                continue;               /* (a damaged bitmap: the system zone's, free) */
            if (fs->dflyn && discard_flying_held(fs, fs->first_data_block + g * fs->bpg + bit))
                continue;               /* (being told: free, but not yet) */
            uint32_t pend = strict && (fs->dlen || fs->dqn) ?
                            discard_pending_held(fs, fs->first_data_block + g * fs->bpg + bit) : 0;
            if (pend) {                 /* (what let it go is not on the disk yet: past its run) */
                k += pend - 1 < n - bit ? pend - 1 : n - bit - 1;
                continue;
            }
            bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
            bitmap_csum(fs, gd, bm, 0);
            bdirty(bm);
            brelse(bm);
            gd->free_blocks = dsk16(ld16(gd->free_blocks) - 1);
            gd_dirty(fs, gb, g, gd);
            brelse(gb);
            sb_add(fs, -1, 0);
            uint32_t got = fs->first_data_block + g * fs->bpg + bit;
            if (!strict && (fs->dlen || fs->dqn))
                discard_unqueue_held(fs, got);  /* (taken all the same: the new owner's, never told) */
            return got;
        }
        if (fresh) {                    /* keep the bitmap just built */
            bitmap_csum(fs, gd, bm, 0);
            bdirty(bm);
            gd_dirty(fs, gb, g, gd);
        }
        brelse(bm);
        brelse(gb);
    }
    return 0;
}

static void discard_commit(struct ext2_fs *fs);

static uint32_t alloc_block(struct ext2_fs *fs, uint32_t goal)
{
    elock(&fs->alloc);
    uint32_t r = alloc_block_held(fs, goal, 1);
    int queued = !r && (fs->dlen || fs->dqn);
    eunlock(&fs->alloc);
    if (!queued)
        return r;
    discard_commit(fs);                 /* (only queued blocks left: made usable, if it can be now) */
    elock(&fs->alloc);
    r = alloc_block_held(fs, goal, 1);
    if (!r)
        r = alloc_block_held(fs, goal, 0);      /* (a commit not to be had now: taken all the same) */
    eunlock(&fs->alloc);
    return r;
}

static void free_block_held(struct ext2_fs *fs, uint32_t blk)
{
    if (!data_ok(fs, blk))
        return;
    uint32_t g = (blk - fs->first_data_block) / fs->bpg;
    uint32_t bit = (blk - fs->first_data_block) % fs->bpg;
    struct ext2_gd *gd;
    struct buf *gb = gd_get(fs, g, &gd);
    if (!gb)
        return;
    if (ld16(gd->flags) & BG_BLOCK_UNINIT) {  /* nothing was allocated there */
        brelse(gb);
        return;
    }
    struct buf *bm = fsread(fs, ld32(gd->block_bitmap));
    if (bm) {
        if (bm->data[bit / 8] & (1 << (bit % 8))) {
            bm->data[bit / 8] &= (uint8_t)~(1 << (bit % 8));
            bitmap_csum(fs, gd, bm, 0);
            bdirty(bm);
            gd->free_blocks = dsk16(ld16(gd->free_blocks) + 1);
            gd_dirty(fs, gb, g, gd);
            sb_add(fs, 1, 0);
            if (!fs->readonly)
                discard_add_held(fs, blk);      /* (not handed out till it is written; -o discard: told then) */
        }
        brelse(bm);
    }
    brelse(gb);
}

static void free_block(struct ext2_fs *fs, uint32_t blk)
{
    elock(&fs->alloc);
    free_block_held(fs, blk);
    eunlock(&fs->alloc);
}

static uint32_t alloc_inode_held(struct ext2_fs *fs, uint32_t goal_group, int dir)
{
    for (uint32_t i = 0; i < fs->ngroups; i++) {
        uint32_t g = (goal_group + i) % fs->ngroups;
        struct ext2_gd *gd;
        struct buf *gb = gd_get(fs, g, &gd);
        if (!gb)
            return 0;
        if (ld16(gd->free_inodes) == 0) {
            brelse(gb);
            continue;
        }
        struct buf *bm;
        if (ld16(gd->flags) & BG_INODE_UNINIT) {  /* never used: an all-free bitmap */
            bm = fszero(fs, ld32(gd->inode_bitmap));
            if (bm) {
                for (uint32_t bit = fs->ipg; bit < fs->bsize * 8; bit++)
                    bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
                gd->flags = dsk16(ld16(gd->flags) & (uint16_t)~BG_INODE_UNINIT);
            }
        } else {
            bm = fsread(fs, ld32(gd->inode_bitmap));
        }
        if (!bm) {
            brelse(gb);
            return 0;
        }
        for (uint32_t bit = 0; bit < fs->ipg; bit++) {
            uint32_t ino = g * fs->ipg + bit + 1;
            if (ino < fs->first_ino || (bm->data[bit / 8] & (1 << (bit % 8))))
                continue;
            bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
            bitmap_csum(fs, gd, bm, 1);
            bdirty(bm);
            brelse(bm);
            gd->free_inodes = dsk16(ld16(gd->free_inodes) - 1);
            if (dir)
                gd->used_dirs = dsk16(ld16(gd->used_dirs) + 1);
            /* the inode table is in use up to here (lazily zeroed tables) */
            if ((fs->csum || fs->gdt_csum) && fs->ipg - ld16(gd->itable_unused) <= bit)
                gd->itable_unused = dsk16(fs->ipg - bit - 1);
            gd_dirty(fs, gb, g, gd);
            brelse(gb);
            sb_add(fs, 0, -1);
            return ino;
        }
        brelse(bm);
        brelse(gb);
    }
    return 0;
}

static uint32_t alloc_inode(struct ext2_fs *fs, uint32_t goal_group, int dir)
{
    elock(&fs->alloc);
    uint32_t r = alloc_inode_held(fs, goal_group, dir);
    eunlock(&fs->alloc);
    return r;
}

static void free_inode_bit_held(struct ext2_fs *fs, uint32_t ino, int dir)
{
    uint32_t g = (ino - 1) / fs->ipg, bit = (ino - 1) % fs->ipg;
    struct ext2_gd *gd;
    struct buf *gb = gd_get(fs, g, &gd);
    if (!gb)
        return;
    struct buf *bm = fsread(fs, ld32(gd->inode_bitmap));
    if (bm) {
        if (bm->data[bit / 8] & (1 << (bit % 8))) {
            bm->data[bit / 8] &= (uint8_t)~(1 << (bit % 8));
            bitmap_csum(fs, gd, bm, 1);
            bdirty(bm);
            gd->free_inodes = dsk16(ld16(gd->free_inodes) + 1);
            if (dir && ld16(gd->used_dirs))
                gd->used_dirs = dsk16(ld16(gd->used_dirs) - 1);
            gd_dirty(fs, gb, g, gd);
            sb_add(fs, 0, 1);
        }
        brelse(bm);
    }
    brelse(gb);
}

static void free_inode_bit(struct ext2_fs *fs, uint32_t ino, int dir)
{
    elock(&fs->alloc);
    free_inode_bit_held(fs, ino, dir);
    eunlock(&fs->alloc);
}

/* ---- inodes ---- */

static struct ext2_info *info(struct inode *ip)
{
    return (struct ext2_info *)ip->fsdata;
}

static uint32_t ino_group(struct ext2_fs *fs, uint32_t ino)
{
    return (ino - 1) / fs->ipg;
}

/* the on-disk inode's place: its block, and the offset in it */
static int inode_loc(struct ext2_fs *fs, uint32_t ino, uint32_t *blk, uint32_t *off)
{
    uint32_t g = ino_group(fs, ino), idx = (ino - 1) % fs->ipg;
    struct ext2_gd *gd;
    struct buf *gb = gd_get(fs, g, &gd);
    if (!gb)
        return -EIO;
    uint64_t byte = (uint64_t)idx * fs->inode_size;
    *blk = ld32(gd->inode_table) + (uint32_t)(byte / fs->bsize);
    *off = (uint32_t)(byte % fs->bsize);
    brelse(gb);
    return 0;
}

/* an inode from the disk's order to the CPU's, or back; its blocks and osd2
   stay as on the disk (ld32, ld16) */
static void raw_swap(struct ext2_inode *r)
{
    if (!CPU_BIG_ENDIAN)
        return;
    uint16_t *h[4] = { &r->mode, &r->uid, &r->gid, &r->links };
    uint32_t *w[12] = { &r->size, &r->atime, &r->ctime, &r->mtime, &r->dtime, &r->blocks, &r->flags, &r->osd1,
                        &r->generation, &r->file_acl, &r->size_high, &r->faddr };
    for (int i = 0; i < 4; i++)
        *h[i] = swap16(*h[i]);
    for (int i = 0; i < 12; i++)
        *w[i] = swap32(*w[i]);
}

static uint32_t dev_from_raw(struct ext2_inode *r)
{
    uint32_t major, minor;
    if (ld32(r->block[0])) {                  /* the old encoding: major 8 bits, minor 8 bits */
        major = (ld32(r->block[0]) >> 8) & 0xFF;
        minor = ld32(r->block[0]) & 0xFF;
    } else {                            /* the new: minor low 8, major 12, minor high 12 */
        major = (ld32(r->block[1]) >> 8) & 0xFFF;
        minor = (ld32(r->block[1]) & 0xFF) | ((ld32(r->block[1]) >> 12) & 0xFFF00);
    }
    return DEV(major, minor);
}

/* osd2 (Linux): blocks_high +0, file_acl_high +2, uid_high +4,
   gid_high +6, checksum_lo +8; past 128 bytes: extra_isize 0x80,
   checksum_hi 0x82 */
#define OSD2_BLOCKS_HI 0
#define OSD2_UID_HI    4
#define OSD2_GID_HI    6
#define OSD2_CSUM_LO   8
#define I_EXTRA_ISIZE  0x80
#define I_CSUM_HI      0x82
#define I_CTIME_EXTRA  0x84             /* then mtime's, atime's: (nanoseconds << 2) | epoch bits */

/* a time on the disk: 32 bits of seconds, signed, and in a large inode
   two more bits of epoch (to 2446) and the nanoseconds, as ext4 */
static uint64_t time_from(uint32_t sec, uint32_t extra, uint32_t *ns)
{
    *ns = extra >> 2;
    if (*ns > 999999999)
        *ns = 0;
    return (uint64_t)((int64_t)(int32_t)sec + ((int64_t)(extra & 3) << 32));
}

static uint32_t time_extra(uint64_t sec, uint32_t ns)
{
    int64_t s = (int64_t)sec;
    return (ns << 2) | (uint32_t)(((s - (int32_t)s) >> 32) & 3);
}

/* metadata_csum: the per-inode seed that inode, extent and directory
   block checksums start from */
static uint32_t inode_seed(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    struct ext2_info *in = info(ip);
    return crc32c_u32(crc32c_u32(fs->seed, in->ino), in->raw.generation);
}

/* the on-disk inode at d (inode_size bytes): its checksum */
static void inode_csum(struct ext2_fs *fs, uint32_t ino, uint8_t *d)
{
    if (!fs->csum)
        return;
    struct ext2_inode *r = (struct ext2_inode *)d;
    int hi = fs->inode_size > 128 && ld16(*(dle16 *)(d + I_EXTRA_ISIZE)) >= 4;
    *(dle16 *)(r->osd2 + OSD2_CSUM_LO) = dsk16(0);
    if (hi)
        *(dle16 *)(d + I_CSUM_HI) = dsk16(0);
    uint32_t c = crc32c_u32(crc32c_u32(fs->seed, ino), to_le32(r->generation));
    c = crc32c(c, d, fs->inode_size);
    *(dle16 *)(r->osd2 + OSD2_CSUM_LO) = dsk16(c);
    if (hi)
        *(dle16 *)(d + I_CSUM_HI) = dsk16(c >> 16);
}

/* struct inode's fields into the raw copy, and that to disk */
static void inode_flush(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    struct ext2_info *in = info(ip);
    struct ext2_inode *r = &in->raw;
    r->mode = (uint16_t)ip->mode;
    r->uid = (uint16_t)ip->uid;         /* the high halves live in osd2 (Linux) */
    r->gid = (uint16_t)ip->gid;
    *(dle16 *)(r->osd2 + OSD2_UID_HI) = dsk16(ip->uid >> 16);
    *(dle16 *)(r->osd2 + OSD2_GID_HI) = dsk16(ip->gid >> 16);
    r->links = (uint16_t)ip->nlink;
    r->size = (uint32_t)ip->size;
    if ((ip->mode & S_IFMT) == S_IFREG || fs->extents)
        r->size_high = (uint32_t)(ip->size >> 32);
    r->atime = (uint32_t)ip->atime;
    r->ctime = (uint32_t)ip->ctime;
    r->mtime = (uint32_t)ip->mtime;
    r->blocks = (uint32_t)ip->blocks;
    if (fs->huge_file)
        *(dle16 *)(r->osd2 + OSD2_BLOCKS_HI) = dsk16(ip->blocks >> 32);
    if (fs->readonly || in->gone)
        return;
    uint32_t blk, off;
    if (inode_loc(fs, in->ino, &blk, &off) < 0)
        return;
    struct buf *b = fsread(fs, blk);
    if (!b)
        return;
    struct ext2_inode d = *r;
    raw_swap(&d);
    memcpy(b->data + off, &d, sizeof d);
    if (fs->inode_size > 128 && ld16(*(dle16 *)(b->data + off + I_EXTRA_ISIZE)) >= 16) {
        uint32_t extra[3] = { time_extra(ip->ctime, ip->ctime_ns), time_extra(ip->mtime, ip->mtime_ns),
                              time_extra(ip->atime, ip->atime_ns) };
        for (int i = 0; i < 3; i++)
            extra[i] = to_le32(extra[i]);
        memcpy(b->data + off + I_CTIME_EXTRA, extra, sizeof extra);
    }
    inode_csum(fs, in->ino, b->data + off);
    bdirty(b);
    brelse(b);
}

static long ext2_read(struct inode *ip, uint64_t off, void *buf, uint64_t n);
static int dir_lookup(struct inode *dir, const char *name, size_t len, struct inode **out);
static int dir_next(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino, uint32_t *mode);

/* (ino <= inodes_count: the table grows to at most inodes_count + 1) */
static void icache_put(uint32_t ino, struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    if (ino >= fs->icap) {
        uint64_t cap = fs->icap ? fs->icap : 256;
        while (cap <= ino)
            cap *= 2;
        if (cap > (uint64_t)fs->inodes_count + 1)
            cap = (uint64_t)fs->inodes_count + 1;
        if (cap <= ino || cap > 0xFFFFFFFFu)
            return;
        struct inode **t = krealloc(fs->icache, cap * sizeof *t);
        if (!t)
            return;
        memset(t + fs->icap, 0, (cap - fs->icap) * sizeof *t);
        fs->icache = t;
        fs->icap = (uint32_t)cap;
    }
    fs->icache[ino] = ip;
}

/* the inode, from the cache or the disk; 0 and *err (-EIO, -ENOMEM,
   -EUCLEAN: damaged) when it cannot be had */
static struct inode *iget_err(struct ext2_fs *fs, uint32_t ino, int *err)
{
    *err = -EUCLEAN;
    if (ino == 0 || ino > fs->inodes_count) {
        corrupt(fs, ino, "inode number");
        return 0;
    }
    if (ino < fs->icap && fs->icache[ino])
        return fs->icache[ino];
    *err = -EIO;
    uint32_t blk, off;
    if (inode_loc(fs, ino, &blk, &off) < 0)
        return 0;
    struct buf *b = fsread(fs, blk);
    if (!b)
        return 0;
    if (ino < fs->icap && fs->icache[ino]) {
        brelse(b);
        return fs->icache[ino];         /* (another read it meanwhile) */
    }
    *err = -ENOMEM;
    struct inode *ip = kzalloc(sizeof *ip);
    struct ext2_info *in = kzalloc(sizeof *in);
    if (!ip || !in) {
        kfree(ip);
        kfree(in);
        brelse(b);
        return 0;
    }
    memcpy(&in->raw, b->data + off, sizeof in->raw);
    raw_swap(&in->raw);
    uint32_t extra[3] = { 0, 0, 0 };    /* ctime, mtime, atime: nanoseconds and epoch bits */
    if (fs->inode_size > 128 && ld16(*(dle16 *)(b->data + off + I_EXTRA_ISIZE)) >= 16)
        memcpy(extra, b->data + off + I_CTIME_EXTRA, sizeof extra);
    for (int i = 0; i < 3; i++)
        extra[i] = to_le32(extra[i]);
    brelse(b);
    if (!raw_inode_ok(fs, &in->raw)) {
        *err = corrupt(fs, ino, "inode");
        kfree(ip);
        kfree(in);
        return 0;
    }
    in->ino = ino;
    struct ext2_inode *r = &in->raw;
    ip->fsdata = in;
    ip->heap = 1;
    ip->ino = ino;
    ip->mode = r->mode;
    ip->uid = r->uid | (uint32_t)ld16(*(dle16 *)(r->osd2 + OSD2_UID_HI)) << 16;
    ip->gid = r->gid | (uint32_t)ld16(*(dle16 *)(r->osd2 + OSD2_GID_HI)) << 16;
    ip->nlink = r->links;
    ip->size = r->size;
    if ((r->mode & S_IFMT) == S_IFREG)
        ip->size |= (uint64_t)r->size_high << 32;
    ip->ctime = time_from(r->ctime, extra[0], &ip->ctime_ns);
    ip->mtime = time_from(r->mtime, extra[1], &ip->mtime_ns);
    ip->atime = time_from(r->atime, extra[2], &ip->atime_ns);
    ip->blocks = r->blocks;
    if (fs->huge_file)
        ip->blocks |= (uint64_t)ld16(*(dle16 *)(r->osd2 + OSD2_BLOCKS_HI)) << 32;
    ip->ops = &ext2_ops;
    ip->sb = fs;
    ip->dev = fs->dev;
    uint32_t type = ip->mode & S_IFMT;
    if (type == S_IFDIR) {
        ip->dyn_lookup = dir_lookup;
        ip->dyn_next = dir_next;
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
        if (ino < fs->icap && fs->icache[ino]) {        /* (the text's read slept: the same) */
            kfree(ip->link);
            kfree(ip);
            kfree(in);
            return fs->icache[ino];
        }
    }
    icache_put(ino, ip);
    return ip;
}

static struct inode *iget(struct ext2_fs *fs, uint32_t ino)
{
    int err;
    return iget_err(fs, ino, &err);
}

/* ip is damaged on the disk (what): from now on its operations fail */
static int inode_bad(struct inode *ip, const char *what)
{
    info(ip)->bad = 1;
    return corrupt(ip->sb, info(ip)->ino, what);
}

/* a data block just allocated: it reads as zeros until written */
static void zero_block(struct ext2_fs *fs, uint32_t b)
{
    struct buf *z = fszero(fs, b);
    if (z) {
        bdirty(z);
        brelse(z);
    }
}

/* ---- extent trees (ext4) ----
   The root lives in i_block (a header and four entries); deeper nodes
   are blocks: a header, up to (bsize - 12) / 12 entries, and with
   metadata_csum a checksum after them. Index entries point at the node
   for the file blocks from their key up to the next key. */

static struct ext_hdr *ext_root(struct inode *ip)
{
    return (struct ext_hdr *)info(ip)->raw.block;
}

static struct ext_leaf *ext_leaves(struct ext_hdr *h)
{
    return (struct ext_leaf *)(h + 1);
}

static struct ext_idx *ext_index(struct ext_hdr *h)
{
    return (struct ext_idx *)(h + 1);
}

static uint32_t ext_len(const struct ext_leaf *e)
{
    return ld16(e->len) > EXT_INIT_MAX ? ld16(e->len) - EXT_INIT_MAX : ld16(e->len);
}

static uint32_t ext_node_max(struct ext2_fs *fs)
{
    return (fs->bsize - sizeof(struct ext_hdr)) / sizeof(struct ext_leaf);
}

/* a tree block changed: its checksum, then dirty */
static void ext_dirty(struct inode *ip, struct buf *b)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->csum) {
        struct ext_hdr *h = (struct ext_hdr *)b->data;
        uint32_t at = sizeof *h + (uint32_t)ld16(h->max) * sizeof(struct ext_leaf);
        if (at + 4 <= fs->bsize)
            *(dle32 *)(b->data + at) = dsk32(crc32c(inode_seed(ip), b->data, at));
    }
    bdirty(b);
}

/* in node h, the index entry covering file block n: the last whose key
   is <= n, or the first */
static int ext_pick(struct ext_hdr *h, uint32_t n)
{
    int k = 0;
    struct ext_idx *x = ext_index(h);
    for (int i = 1; i < ld16(h->entries); i++)
        if (ld32(x[i].block) <= n)
            k = i;
    return k;
}

/* the path from the root to the leaf for file block n */
struct ext_path {
    struct buf *b;                      /* 0: the root, in the inode */
    struct ext_hdr *h;
    int pick;                           /* the index entry taken (index nodes) */
};

static void ext_path_free(struct ext_path *p, int depth)
{
    for (int i = 0; i <= depth; i++)
        if (p[i].b)
            brelse(p[i].b);
}

/* walk to the leaf for n; returns the depth (the leaf's level), or -1
   (a node is damaged: the inode is marked bad; or an I/O error). Each
   node on the way is checked as it is read. */
static int ext_walk(struct inode *ip, uint32_t n, struct ext_path *p)
{
    struct ext2_fs *fs = ip->sb;
    struct ext_hdr *h = ext_root(ip);
    if (info(ip)->bad)
        return -1;
    if (!ext_node_ok(fs, h, 4, -1)) {
        inode_bad(ip, "extent tree root");
        return -1;
    }
    int depth = ld16(h->depth);
    p[0].b = 0;
    p[0].h = h;
    for (int l = 0; l < depth; l++) {
        if (ld16(p[l].h->entries) == 0) {
            inode_bad(ip, "extent index");
            ext_path_free(p, l);
            return -1;
        }
        p[l].pick = ext_pick(p[l].h, n);
        struct buf *b = fsread(fs, ld32(ext_index(p[l].h)[p[l].pick].leaf_lo));
        if (!b) {
            ext_path_free(p, l);
            return -1;
        }
        p[l + 1].b = b;
        p[l + 1].h = (struct ext_hdr *)b->data;
        if (!ext_node_ok(fs, p[l + 1].h, ext_node_max(fs), depth - l - 1)) {
            inode_bad(ip, "extent node");
            ext_path_free(p, l + 1);
            return -1;
        }
    }
    return depth;
}

/* node h (cap entries where it lies) has room for one more, and at is a
   place in it: checked again just before entries move, after anything
   that may sleep (another thread may have changed a shared block) */
static int ext_room_ok(const struct ext_hdr *h, uint32_t cap, int at)
{
    return ext_hdr_ok(h, cap) && ld16(h->entries) < ld16(h->max) && at >= 0 && at <= ld16(h->entries);
}

static void ext_node_dirty(struct inode *ip, struct ext_path *p, int l)
{
    if (p[l].b)
        ext_dirty(ip, p[l].b);
    /* the root: the inode is written by the caller */
}

/* the extent holding n in a leaf, or 0 */
static struct ext_leaf *ext_in_leaf(struct ext_hdr *h, uint32_t n)
{
    struct ext_leaf *e = ext_leaves(h);
    for (int i = 0; i < ld16(h->entries); i++)
        if (n >= ld32(e[i].block) && n - ld32(e[i].block) < ext_len(&e[i]))
            return &e[i];
    return 0;
}

/* a new tree block for ip, near goal, with an empty header at depth */
static struct buf *ext_new_node(struct inode *ip, uint32_t goal, int depth, uint32_t *blk)
{
    struct ext2_fs *fs = ip->sb;
    uint32_t b = alloc_block(fs, goal);
    if (!b)
        return 0;
    struct buf *nb = fszero(fs, b);
    if (!nb) {
        free_block(fs, b);
        return 0;
    }
    struct ext_hdr *h = (struct ext_hdr *)nb->data;
    h->magic = dsk16(EXT_MAGIC);
    h->max = dsk16((uint16_t)ext_node_max(fs));
    h->depth = dsk16(depth);
    ip->blocks += fs->bsize / 512;
    *blk = b;
    return nb;
}

/* ip's inode on the disk now (a tree's root changed: what it points to
   is there already, and what it no longer covers waits for it) */
static void inode_write_now(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    inode_flush(ip);
    uint32_t blk, off;
    if (fs->readonly || info(ip)->gone || inode_loc(fs, info(ip)->ino, &blk, &off) < 0)
        return;
    struct buf *b = fsread(fs, blk);
    if (b) {
        bwrite_held(b);
        brelse(b);
    }
}

/* a node ext_new_node made, not used after all */
static void ext_new_node_drop(struct inode *ip, struct buf *nb, uint32_t blk)
{
    struct ext2_fs *fs = ip->sb;
    brelse(nb);
    free_block(fs, blk);
    ip->blocks -= fs->bsize / 512;
}

/* make room on the way to n: grow the root by a level, or split the
   lowest full node whose parent has room. 0, or -ENOSPC/-EIO. */
static int ext_make_room(struct inode *ip, uint32_t n, struct ext_path *p, int depth)
{
    struct ext2_fs *fs = ip->sb;
    uint32_t goal = fs->first_data_block + ino_group(fs, info(ip)->ino) * fs->bpg;
    int l = depth;
    while (l > 0 && ld16(p[l - 1].h->entries) >= ld16(p[l - 1].h->max))
        l--;                            /* p[l] is full, and so is its parent */
    if (l == 0) {
        /* the root is full: its entries move to a new block below it */
        struct ext_hdr *root = p[0].h;
        if (ld16(root->depth) >= EXT_MAX_DEPTH)
            return -ENOSPC;
        uint32_t blk;
        struct buf *nb = ext_new_node(ip, goal, ld16(root->depth), &blk);
        if (!nb)
            return -ENOSPC;
        if (!ext_hdr_ok(root, 4)) {
            ext_new_node_drop(ip, nb, blk);
            return inode_bad(ip, "extent tree root");
        }
        struct ext_hdr *h = (struct ext_hdr *)nb->data;
        h->entries = dsk16(ld16(root->entries));
        memcpy(h + 1, root + 1, (size_t)ld16(root->entries) * sizeof(struct ext_leaf));
        ext_dirty(ip, nb);
        bwrite_held(nb);                /* (on the disk before the root points to it: a cut
                                           between them would leave a tree through an unwritten
                                           block, every extent of the file lost with it) */
        brelse(nb);
        uint32_t key = ld16(root->depth) ? ld32(ext_index(root)[0].block) : ld32(ext_leaves(root)[0].block);
        root->depth = dsk16(ld16(root->depth) + 1);
        root->entries = dsk16(1);
        struct ext_idx *x = ext_index(root);
        memset(x, 0, sizeof *x);
        x->block = dsk32(key);
        x->leaf_lo = dsk32(blk);
        return 0;
    }
    /* split p[l] (full) into two; the parent p[l-1] gains an entry */
    struct ext_hdr *h = p[l].h;
    uint32_t blk;
    struct buf *nb = ext_new_node(ip, ld32(ext_index(p[l - 1].h)[p[l - 1].pick].leaf_lo), ld16(h->depth), &blk);
    if (!nb)
        return -ENOSPC;
    /* (that may have slept: the two nodes are checked again) */
    if (!ext_hdr_ok(h, ext_node_max(fs)) || ld16(h->entries) == 0 ||
        !ext_room_ok(p[l - 1].h, l - 1 ? ext_node_max(fs) : 4, p[l - 1].pick + 1)) {
        ext_new_node_drop(ip, nb, blk);
        return inode_bad(ip, "extent node");
    }
    struct ext_hdr *nh = (struct ext_hdr *)nb->data;
    int move, appending;
    uint32_t key;
    if (ld16(h->depth) == 0) {
        struct ext_leaf *e = ext_leaves(h);
        appending = n >= ld32(e[ld16(h->entries) - 1].block);
        move = appending ? 0 : ld16(h->entries) / 2;      /* appending: a fresh leaf for n */
        key = appending ? n : ld32(e[ld16(h->entries) - move].block);
    } else {
        struct ext_idx *x = ext_index(h);
        appending = n >= ld32(x[ld16(h->entries) - 1].block);
        move = appending ? 1 : ld16(h->entries) / 2;
        key = ld32(x[ld16(h->entries) - move].block);
    }
    memcpy(nh + 1, (struct ext_leaf *)(h + 1) + (ld16(h->entries) - move),
           (size_t)move * sizeof(struct ext_leaf));
    nh->entries = dsk16(move);
    ext_dirty(ip, nb);
    /* on the disk in this order, so a cut anywhere leaves every extent
       reachable: the new node, then the parent pointing to it, and only
       then the old node without what moved (until then both have it) */
    bwrite_held(nb);
    brelse(nb);
    struct ext_hdr *ph = p[l - 1].h;
    struct ext_idx *px = ext_index(ph);
    int at = p[l - 1].pick + 1;
    memmove(&px[at + 1], &px[at], (size_t)(ld16(ph->entries) - at) * sizeof *px);
    memset(&px[at], 0, sizeof *px);
    px[at].block = dsk32(key);
    px[at].leaf_lo = dsk32(blk);
    ph->entries = dsk16(ld16(ph->entries) + 1);
    ext_node_dirty(ip, p, l - 1);
    if (move) {
        if (p[l - 1].b)
            bwrite_held(p[l - 1].b);
        else
            inode_write_now(ip);        /* (the parent is the root, in the inode) */
        h->entries = dsk16((ld16(h->entries) - move));
        ext_node_dirty(ip, p, l);
    }
    return 0;
}

/* the disk block for file block n in an extent-mapped file; with create,
   allocate it. 0: a hole (or a preallocated block), or no space. */
static uint32_t ext_bmap(struct inode *ip, uint32_t n, int create)
{
    struct ext2_fs *fs = ip->sb;
    struct ext_path p[EXT_MAX_DEPTH + 1];
    for (int tries = 0; tries < 2 * EXT_MAX_DEPTH + 4; tries++) {
        int depth = ext_walk(ip, n, p);
        if (depth < 0)
            return 0;
        struct ext_hdr *leaf = p[depth].h;
        struct ext_leaf *e = ext_in_leaf(leaf, n);
        if (e && ld16(e->len) <= EXT_INIT_MAX) {
            uint32_t pb = ld32(e->start_lo) + (n - ld32(e->block));
            ext_path_free(p, depth);
            return pb;
        }
        if (!create) {
            ext_path_free(p, depth);
            return 0;
        }
        if (e) {
            /* preallocated: zero it on the disk, and it holds data from now */
            uint32_t len = ext_len(e);
            for (uint32_t i = 0; i < len; i++)
                zero_block(fs, ld32(e->start_lo) + i);
            e->len = dsk16(len);
            ext_node_dirty(ip, p, depth);
            inode_flush(ip);
            ext_path_free(p, depth);
            continue;
        }
        /* the extent before n: grow it when the next disk block is free */
        struct ext_leaf *ex = ext_leaves(leaf), *prev = 0;
        int at = 0;
        while (at < ld16(leaf->entries) && ld32(ex[at].block) < n)
            at++;
        if (at > 0)
            prev = &ex[at - 1];
        uint32_t goal = prev ? ld32(prev->start_lo) + (n - ld32(prev->block))
                             : fs->first_data_block + ino_group(fs, info(ip)->ino) * fs->bpg;
        if (prev && ld16(prev->len) < EXT_INIT_MAX && ld32(prev->block) + ld16(prev->len) == n) {
            uint32_t want = ld32(prev->start_lo) + ld16(prev->len);
            uint32_t got = alloc_block(fs, want);
            if (!got) {
                ext_path_free(p, depth);
                return 0;
            }
            if (got == want) {
                zero_block(fs, got);
                prev->len = dsk16(ld16(prev->len) + 1);
                ext_node_dirty(ip, p, depth);
                ip->blocks += fs->bsize / 512;
                ext_path_free(p, depth);
                inode_flush(ip);
                return got;
            }
            free_block(fs, got);            /* not contiguous: a new extent below */
        }
        if (ld16(leaf->entries) >= ld16(leaf->max)) {
            int r = ext_make_room(ip, n, p, depth);
            ext_path_free(p, depth);
            inode_flush(ip);
            if (r < 0)
                return 0;
            continue;                   /* walk again */
        }
        uint32_t pb = alloc_block(fs, goal);
        if (!pb) {
            ext_path_free(p, depth);
            return 0;
        }
        zero_block(fs, pb);
        if (!ext_room_ok(leaf, depth ? ext_node_max(fs) : 4, at)) {   /* (after a sleep) */
            free_block(fs, pb);
            ext_path_free(p, depth);
            inode_bad(ip, "extent leaf");
            return 0;
        }
        memmove(&ex[at + 1], &ex[at], (size_t)(ld16(leaf->entries) - at) * sizeof *ex);
        memset(&ex[at], 0, sizeof *ex);
        ex[at].block = dsk32(n);
        ex[at].len = dsk16(1);
        ex[at].start_lo = dsk32(pb);
        leaf->entries = dsk16(ld16(leaf->entries) + 1);
        ext_node_dirty(ip, p, depth);
        /* a new first entry: the keys above must not exceed it */
        if (at == 0)
            for (int l = depth - 1; l >= 0; l--) {
                struct ext_idx *x = &ext_index(p[l].h)[p[l].pick];
                if (ld32(x->block) <= n)
                    break;
                x->block = dsk32(n);
                ext_node_dirty(ip, p, l);
            }
        ip->blocks += fs->bsize / 512;
        ext_path_free(p, depth);
        inode_flush(ip);
        return pb;
    }
    return 0;
}

static void free_run(struct inode *ip, uint32_t start, uint32_t len)
{
    struct ext2_fs *fs = ip->sb;
    for (uint32_t i = 0; i < len; i++) {
        free_block(fs, start + i);
        ip->blocks -= fs->bsize / 512;
    }
}

/* drop the mappings of file blocks from keep on, below node h */
static void ext_trunc(struct inode *ip, struct ext_hdr *h, uint32_t keep)
{
    struct ext2_fs *fs = ip->sb;
    int out = 0;
    int n = ld16(h->entries);                 /* (checked by the caller; free_block sleeps) */
    if (ld16(h->depth) == 0) {
        struct ext_leaf *e = ext_leaves(h);
        for (int i = 0; i < n; i++) {
            uint32_t len = ext_len(&e[i]);
            if (ld32(e[i].block) >= keep) {
                free_run(ip, ld32(e[i].start_lo), len);
                continue;
            }
            if (ld32(e[i].block) + len > keep) {
                uint32_t left = keep - ld32(e[i].block);
                free_run(ip, ld32(e[i].start_lo) + left, len - left);
                e[i].len = dsk16((ld16(e[i].len) > EXT_INIT_MAX ? left + EXT_INIT_MAX : left));
            }
            e[out++] = e[i];
        }
    } else {
        struct ext_idx *x = ext_index(h);
        for (int i = 0; i < n; i++) {
            if (i + 1 < n && ld32(x[i + 1].block) <= keep) {
                x[out++] = x[i];        /* wholly kept */
                continue;
            }
            struct buf *b = fsread(fs, ld32(x[i].leaf_lo));
            if (!b) {
                x[out++] = x[i];
                continue;
            }
            struct ext_hdr *ch = (struct ext_hdr *)b->data;
            int left = 1;               /* a damaged node stays, and its blocks */
            if (ext_node_ok(fs, ch, ext_node_max(fs), ld16(h->depth) - 1)) {
                ext_trunc(ip, ch, ld32(x[i].block) >= keep ? 0 : keep);
                left = ld16(ch->entries);
                ext_dirty(ip, b);
            } else {
                inode_bad(ip, "extent node");
            }
            brelse(b);
            if (left) {
                x[out++] = x[i];
            } else {
                free_block(fs, ld32(x[i].leaf_lo));
                ip->blocks -= fs->bsize / 512;
            }
        }
    }
    h->entries = dsk16(out);
}

static void ext_free_from(struct inode *ip, uint32_t keep)
{
    struct ext2_fs *fs = ip->sb;
    struct ext_hdr *h = ext_root(ip);
    if (!ext_node_ok(fs, h, 4, -1)) {
        inode_bad(ip, "extent tree root");
        return;
    }
    ext_trunc(ip, h, keep);
    if (ld16(h->entries) == 0 && ld16(h->depth)) {
        h->depth = dsk16(0);/* empty: a leaf again */
        h->max = dsk16(4);
    }
    /* a root left with one child that fits in it takes the child's place */
    while (ld16(h->depth) && ld16(h->entries) == 1) {
        uint32_t child = ld32(ext_index(h)[0].leaf_lo);
        struct buf *b = fsread(fs, child);
        if (!b)
            break;
        struct ext_hdr *ch = (struct ext_hdr *)b->data;
        if (!ext_node_ok(fs, ch, ext_node_max(fs), ld16(h->depth) - 1) || ld16(ch->entries) > 4) {
            brelse(b);
            break;
        }
        h->depth = dsk16(ld16(ch->depth));
        h->entries = dsk16(ld16(ch->entries));
        memcpy(h + 1, ch + 1, (size_t)ld16(ch->entries) * sizeof(struct ext_leaf));
        brelse(b);
        free_block(fs, child);
        ip->blocks -= fs->bsize / 512;
    }
}

/* the first file block of the leaf after the one p leads to, or 0 */
static uint32_t ext_next_leaf(struct ext_path *p, int depth)
{
    for (int l = depth - 1; l >= 0; l--)
        if (p[l].pick + 1 < ld16(p[l].h->entries))
            return ld32(ext_index(p[l].h)[p[l].pick + 1].block);
    return 0;
}

/* node p[l]'s first entry changed: the index entries above it take its
   key (each must equal its child's first, as e2fsck checks) */
static void ext_fix_keys(struct inode *ip, struct ext_path *p, int l)
{
    for (; l > 0 && ld16(p[l].h->entries); l--) {
        struct ext_hdr *h = p[l].h;
        uint32_t key = ld16(h->depth) ? ld32(ext_index(h)[0].block) : ld32(ext_leaves(h)[0].block);
        struct ext_idx *x = &ext_index(p[l - 1].h)[p[l - 1].pick];
        if (ld32(x->block) == key)
            break;
        x->block = dsk32(key);
        ext_node_dirty(ip, p, l - 1);
        if (p[l - 1].pick != 0)
            break;                      /* the parent's own first key is the same */
    }
}

/* a leaf (below the root) left empty goes, and so does each index node
   above it that it leaves empty; the root, emptied, is a leaf again */
static void ext_drop_empty(struct inode *ip, struct ext_path *p, int depth)
{
    struct ext2_fs *fs = ip->sb;
    int l = depth;
    for (; l > 0 && ld16(p[l].h->entries) == 0; l--) {
        struct ext_hdr *ph = p[l - 1].h;
        struct ext_idx *px = ext_index(ph);
        int at = p[l - 1].pick;
        if (!ext_hdr_ok(ph, l - 1 ? ext_node_max(fs) : 4) || at >= ld16(ph->entries)) {
            inode_bad(ip, "extent index");      /* (changed while free_block slept) */
            return;
        }
        uint32_t gone = ld32(px[at].leaf_lo);
        memmove(&px[at], &px[at + 1], (size_t)(ld16(ph->entries) - at - 1) * sizeof *px);
        ph->entries = dsk16(ld16(ph->entries) - 1);
        ext_node_dirty(ip, p, l - 1);
        free_block(fs, gone);
        ip->blocks -= fs->bsize / 512;
    }
    struct ext_hdr *root = p[0].h;
    if (ld16(root->entries) == 0 && ld16(root->depth)) {
        root->depth = dsk16(0);
        root->max = dsk16(4);
    } else {
        ext_fix_keys(ip, p, l);         /* p[l] lost an entry: maybe its first */
    }
}

/* put the extent (n, len blocks at disk block pb; uninit: not yet
   written) in the tree, where nothing maps n. 0, or -ENOSPC/-EIO. */
static int ext_insert(struct inode *ip, uint32_t n, uint32_t pb, uint32_t len, int uninit)
{
    struct ext_path p[EXT_MAX_DEPTH + 1];
    for (int tries = 0; tries < 2 * EXT_MAX_DEPTH + 4; tries++) {
        int depth = ext_walk(ip, n, p);
        if (depth < 0)
            return -EIO;
        struct ext_hdr *leaf = p[depth].h;
        if (ld16(leaf->entries) >= ld16(leaf->max)) {
            int r = ext_make_room(ip, n, p, depth);
            ext_path_free(p, depth);
            inode_flush(ip);
            if (r < 0)
                return r;
            continue;
        }
        struct ext_leaf *ex = ext_leaves(leaf);
        int at = 0;
        while (at < ld16(leaf->entries) && ld32(ex[at].block) < n)
            at++;
        memmove(&ex[at + 1], &ex[at], (size_t)(ld16(leaf->entries) - at) * sizeof *ex);
        memset(&ex[at], 0, sizeof *ex);
        ex[at].block = dsk32(n);
        ex[at].len = dsk16(uninit ? len + EXT_INIT_MAX : len);
        ex[at].start_lo = dsk32(pb);
        leaf->entries = dsk16(ld16(leaf->entries) + 1);
        ext_node_dirty(ip, p, depth);
        if (at == 0)
            for (int l = depth - 1; l >= 0; l--) {
                struct ext_idx *x = &ext_index(p[l].h)[p[l].pick];
                if (ld32(x->block) <= n)
                    break;
                x->block = dsk32(n);
                ext_node_dirty(ip, p, l);
            }
        ext_path_free(p, depth);
        inode_flush(ip);
        return 0;
    }
    return -EIO;
}

/* unmap and free file blocks [a, b) of an extent-mapped file: extents
   inside go, those across an end are cut, one around the whole range
   becomes two */
static int ext_punch(struct inode *ip, uint32_t a, uint32_t b)
{
    struct ext_path p[EXT_MAX_DEPTH + 1];
    uint32_t n = a;
    while (n < b) {
        int depth = ext_walk(ip, n, p);
        if (depth < 0)
            return -EIO;
        struct ext_hdr *leaf = p[depth].h;
        struct ext_leaf *e = ext_leaves(leaf);
        int i = 0;
        while (i < ld16(leaf->entries) && (ld32(e[i].block) + ext_len(&e[i]) <= n || ld32(e[i].block) >= b))
            i++;
        if (i == ld16(leaf->entries)) {       /* nothing here: the next leaf */
            uint32_t next = ext_next_leaf(p, depth);
            ext_path_free(p, depth);
            if (next <= n || next >= b)
                break;
            n = next;
            continue;
        }
        uint32_t s = ld32(e[i].block), len = ext_len(&e[i]), pb = ld32(e[i].start_lo);
        int uninit = ld16(e[i].len) > EXT_INIT_MAX;
        uint32_t lo = s > a ? s : a, hi = s + len < b ? s + len : b;
        if (lo > s && hi < s + len) {
            /* the part after the hole first, as an extent of its own */
            ext_path_free(p, depth);
            int r = ext_insert(ip, hi, pb + (hi - s), s + len - hi, uninit);
            if (r < 0)
                return r;
            /* then the extent ends where that one begins (found again:
               the tree may have changed), and the hole is cut from its back */
            depth = ext_walk(ip, s, p);
            if (depth < 0)
                return -EIO;
            leaf = p[depth].h;
            e = ext_leaves(leaf);
            for (i = 0; i < ld16(leaf->entries); i++)
                if (ld32(e[i].block) == s) {
                    e[i].len = dsk16(uninit ? hi - s + EXT_INIT_MAX : hi - s);
                    ext_node_dirty(ip, p, depth);
                    break;
                }
            ext_path_free(p, depth);
            inode_flush(ip);
            continue;
        }
        if (lo == s && hi == s + len) {
            memmove(&e[i], &e[i + 1], (size_t)(ld16(leaf->entries) - i - 1) * sizeof *e);
            leaf->entries = dsk16(ld16(leaf->entries) - 1);
        } else if (lo == s) {           /* the front goes */
            e[i].block = dsk32(hi);
            e[i].start_lo = dsk32(pb + (hi - s));
            e[i].len = dsk16(uninit ? s + len - hi + EXT_INIT_MAX : s + len - hi);
        } else {                        /* the back goes */
            e[i].len = dsk16(uninit ? lo - s + EXT_INIT_MAX : lo - s);
        }
        ext_node_dirty(ip, p, depth);
        if (ld16(leaf->entries) == 0)
            ext_drop_empty(ip, p, depth);
        else if (lo == s)
            ext_fix_keys(ip, p, depth);
        ext_path_free(p, depth);
        free_run(ip, pb + (lo - s), hi - lo);   /* (it sleeps: the tree is done with) */
        inode_flush(ip);
        n = hi;
    }
    return 0;
}

/* ---- the block map ---- */

/* the disk block holding block n of the file; with create, allocate it
   (and any indirect blocks on the way). 0: a hole, or no space. */
static uint32_t bmap(struct inode *ip, uint32_t n, int create)
{
    struct ext2_fs *fs = ip->sb;
    struct ext2_info *in = info(ip);
    if (in->bad)
        return 0;
    if (in->raw.flags & EXTENTS_FL)
        return ext_bmap(ip, n, create);
    uint32_t per = fs->bsize / 4;
    uint32_t goal = fs->first_data_block + ino_group(fs, in->ino) * fs->bpg;
    if (n < 12) {
        if (!ld32(in->raw.block[n]) && create) {
            uint32_t b = alloc_block(fs, goal);
            if (!b)
                return 0;
            struct buf *z = fszero(fs, b);
            brelse(z);
            in->raw.block[n] = dsk32(b);
            ip->blocks += fs->bsize / 512;
        }
        return ld32(in->raw.block[n]);
    }
    n -= 12;
    int levels;
    dle32 *slot;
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
    if (!ld32(*slot)) {
        if (!create)
            return 0;
        uint32_t b = alloc_block(fs, goal);
        if (!b)
            return 0;
        struct buf *z = fszero(fs, b);
        brelse(z);
        *slot = dsk32(b);
        ip->blocks += fs->bsize / 512;
    }
    uint32_t blk = ld32(*slot);
    for (int level = levels; level > 0; level--) {
        if (!data_ok(fs, blk)) {
            inode_bad(ip, "indirect block");
            return 0;
        }
        uint32_t div = 1;
        for (int i = 1; i < level; i++)
            div *= per;
        uint32_t idx = (n / div) % per;
        struct buf *b = fsread(fs, blk);
        if (!b)
            return 0;
        dle32 *e = (dle32 *)b->data + idx;
        if (!ld32(*e)) {
            if (!create) {
                brelse(b);
                return 0;
            }
            uint32_t nb = alloc_block(fs, goal);
            if (!nb) {
                brelse(b);
                return 0;
            }
            struct buf *z = fszero(fs, nb);
            brelse(z);
            *e = dsk32(nb);
            bdirty(b);
            ip->blocks += fs->bsize / 512;
        }
        blk = ld32(*e);
        brelse(b);
    }
    if (!data_ok(fs, blk)) {
        inode_bad(ip, "block number");
        return 0;
    }
    return blk;
}

/* free the blocks of an indirect tree from index first up to last;
   returns whether the whole tree went */
static int free_tree(struct inode *ip, uint32_t blk, int level, uint64_t first, uint64_t last)
{
    struct ext2_fs *fs = ip->sb;
    uint32_t per = fs->bsize / 4;
    uint32_t span = 1;
    for (int i = 1; i < level; i++)
        span *= per;
    if (!data_ok(fs, blk)) {
        inode_bad(ip, "indirect block");
        return 0;                       /* kept: not ours to free */
    }
    struct buf *b = fsread(fs, blk);
    if (!b)
        return 0;
    dle32 *e = (dle32 *)b->data;
    int all = 1;
    for (uint32_t i = 0; i < per; i++) {
        if (!ld32(e[i]))
            continue;
        uint64_t lo = (uint64_t)i * span;
        if (lo + span <= first || lo >= last) {
            all = 0;                    /* wholly kept */
            continue;
        }
        uint64_t sub = first > lo ? first - lo : 0;
        uint64_t sub_last = last - lo < span ? last - lo : span;
        int gone;
        if (level == 1) {
            gone = 1;
            free_block(fs, ld32(e[i]));
            ip->blocks -= fs->bsize / 512;
        } else {
            gone = free_tree(ip, ld32(e[i]), level - 1, sub, sub_last);
        }
        if (gone) {
            e[i] = dsk32(0);
            bdirty(b);
        } else {
            all = 0;
        }
    }
    brelse(b);
    if (all) {
        free_block(fs, blk);
        ip->blocks -= fs->bsize / 512;
    }
    return all;
}

/* drop the blocks of a block-mapped file from block from up to to (an
   indirect block goes with the last block under it) */
static void free_range(struct inode *ip, uint64_t from, uint64_t to)
{
    struct ext2_fs *fs = ip->sb;
    struct ext2_info *in = info(ip);
    uint32_t per = fs->bsize / 4;
    for (uint64_t i = from; i < 12 && i < to; i++)
        if (ld32(in->raw.block[i])) {
            free_block(fs, ld32(in->raw.block[i]));
            in->raw.block[i] = dsk32(0);
            ip->blocks -= fs->bsize / 512;
        }
    uint64_t base = 12;
    uint64_t spans[3] = { per, (uint64_t)per * per, (uint64_t)per * per * per };
    for (int l = 0; l < 3; l++) {
        dle32 *slot = &in->raw.block[12 + l];
        if (ld32(*slot) && from < base + spans[l] && to > base) {
            uint64_t first = from > base ? from - base : 0;
            uint64_t last = to - base < spans[l] ? to - base : spans[l];
            if (free_tree(ip, ld32(*slot), l + 1, first, last))
                *slot = dsk32(0);
        }
        base += spans[l];
    }
}

/* drop the file's blocks from block keep on */
static void free_from(struct inode *ip, uint32_t keep)
{
    discard_op_begin(ip->sb);
    if (info(ip)->raw.flags & EXTENTS_FL)
        ext_free_from(ip, keep);
    else
        free_range(ip, keep, ~0ULL);
    discard_op_end(ip);
}

/* ---- file data ---- */

/* What read() read goes into the page cache as well (ticket 0223): the
   block cache is an eighth of the RAM, the page cache may have all that is
   free but frames_low, which stays for the kernel's own allocations (tmpfs,
   page tables, sockets: they do not reclaim). At that mark older pages make
   room, and none is added if none can go. Never waits, never fails: the
   reader has its bytes already. */
uint64_t ext2_cached;                   /* its pages, all filesystems' (/proc/meminfo's Cached) */
static void cached(struct inode *ip, int by)
{
    ext2_cached += (uint64_t)(int64_t)by;
    info(ip)->ncached += (uint64_t)(int64_t)by;
}

#define FILL_MIN_RAM (64ull << 20)      /* (a smaller machine's RAM is its programs') */

static void cache_fill(struct inode *ip, uint64_t pg, const void *data)
{
    if (!frames_low || (frames_free() <= frames_low && !ext2_reclaim(64, 0)))
        return;
    if (fs_ensure_pages(ip, pg + 1) < 0)
        return;
    uint64_t frame = frame_alloc_at(pg * PAGE_SIZE);        /* (zeroed: past the end stays 0) */
    if (!frame)
        return;
    if (memcg_charge(current, frame, 1, MEMCG_FILE, MEMCG_TRY) < 0) {
        frame_free(frame);
        return;
    }
    uint64_t left = ip->size - pg * PAGE_SIZE;
    memcpy(P2V(frame), data, left < PAGE_SIZE ? left : PAGE_SIZE);
    ip->pages[pg] = frame;
    cached(ip, 1);
}

/* fill: into the page cache too */
static long ext2_read_unl(struct inode *ip, uint64_t off, void *buf, uint64_t n, int fill)
{
    struct ext2_fs *fs = ip->sb;
    if (info(ip)->bad)
        return -EUCLEAN;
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
            info(ip)->used = 1;
            done += chunk;
            continue;
        }
        uint32_t pb = bmap(ip, lb, 0);
        if (pb) {
            struct buf *b = fsread(fs, pb);
            if (!b)
                return done ? (long)done : -EIO;
            memcpy((char *)buf + done, b->data + in, chunk);
            if (fill && fs->bsize == PAGE_SIZE)
                cache_fill(ip, pg, b->data);
            brelse(b);
        } else if (info(ip)->bad) {
            return done ? (long)done : -EUCLEAN;    /* not a hole: damaged */
        } else {
            memset((char *)buf + done, 0, chunk);
        }
        done += chunk;
    }
    return (long)n;
}

static long ext2_read(struct inode *ip, uint64_t off, void *buf, uint64_t n)
{
    ilock(ip);
    long r = ext2_read_unl(ip, off, buf, n, 1);
    iunlock(ip);
    return r;
}

/* ---- the page cache: file pages programs map (the ELF loader) ---- */

static int ext2_getpage_unl(struct inode *ip, uint64_t index, uint64_t *pa)
{
    struct ext2_info *in = info(ip);
    *pa = 0;
    if (index * PAGE_SIZE >= ip->size)
        return 0;
    if (in->given == in->given_end)
        in->given = index, in->given_end = index + 1;
    else if (index < in->given)
        in->given = index;
    else if (index >= in->given_end)
        in->given_end = index + 1;
    if (index < ip->npages && ip->pages[index]) {
        *pa = ip->pages[index];
        info(ip)->used = 1;
        return 0;
    }
    if (fs_ensure_pages(ip, index + 1) < 0)
        return -ENOMEM;
    uint64_t frame = frame_alloc_at(index * PAGE_SIZE);     /* zeroed: the tail past the end stays 0 */
    if (!frame) {
        if (current)
            memcg_forget(current);
        return -ENOMEM;
    }
    if (memcg_charge(current, frame, 1, MEMCG_FILE, MEMCG_WAIT) < 0) {
        frame_free(frame);
        return -ENOMEM;
    }
    if (ext2_read_unl(ip, index * PAGE_SIZE, P2V(frame), PAGE_SIZE, 0) < 0) {   /* (the caller has the lock; the page is put in below) */
        frame_free(frame);
        return -EIO;
    }
    ip->pages[index] = *pa = frame;
    cached(ip, 1);
    return 0;
}

/* forget cached pages from index on; programs that map them keep theirs */
static void cache_drop(struct inode *ip, uint64_t from)
{
    for (uint64_t i = from; i < ip->npages; i++)
        if (ip->pages[i]) {
            frame_free(ip->pages[i]);
            ip->pages[i] = 0;
            cached(ip, -1);
        }
    if (from < ip->npages)
        ip->npages = from;
}

/* its contents changed: mtime and ctime; its own (a link, a rename): the ctime */
static void touch(struct inode *ip)
{
    fs_stamp(ip, FS_MTIME | FS_CTIME);
}

static void touch_c(struct inode *ip)
{
    fs_stamp(ip, FS_CTIME);
}

static long write_range_unl(struct inode *ip, uint64_t off, const void *buf, uint64_t n,
                            int to_cache);

static long write_range(struct inode *ip, uint64_t off, const void *buf, uint64_t n, int to_cache)
{
    ilock(ip);
    long r = write_range_unl(ip, off, buf, n, to_cache);
    iunlock(ip);
    return r;
}

static long ext2_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n)
{
    return write_range(ip, off, buf, n, 1);
}

/* shared writable mappings changed cached pages: put them on the disk
   (only those ever handed out: an fsync does not write again all that
   read() left in the cache, ticket 0223) */
static int ext2_writeback_unl(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->gone || fs->readonly)
        return 0;
    for (uint64_t i = info(ip)->given; i < info(ip)->given_end && i < ip->npages && i * PAGE_SIZE < ip->size; i++) {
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
static long write_range_unl(struct inode *ip, uint64_t off, const void *buf, uint64_t n,
                            int to_cache)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->readonly)
        return -EROFS;
    if (info(ip)->bad)
        return -EUCLEAN;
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
        fs->unread = 0;
        uint32_t pb = bmap(ip, lb, 1);
        if (!pb) {
            err = info(ip)->bad ? -EUCLEAN : no_space(fs);
            break;
        }
        /* a whole block is not read first */
        struct buf *b = in == 0 && chunk == fs->bsize ? bget_whole(fs->bdev, pb) : fsread(fs, pb);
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

static int ext2_truncate_unl(struct inode *ip, uint64_t size)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->readonly)
        return -EROFS;
    if (info(ip)->bad)
        return -EUCLEAN;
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
            struct buf *b = pb ? fsread(fs, pb) : 0;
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

/* fallocate's PUNCH_HOLE (and ZERO_RANGE, for an extent-mapped file, as
   ext4 has it): the whole blocks inside the range are freed, the parts
   of others zeroed. Mapped writes are put on the disk first, and the
   cached pages over the range are dropped, so none of them writes the
   freed blocks back. */
static int ext2_punch_unl(struct inode *ip, uint64_t off, uint64_t len, int zero_range)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->readonly)
        return -EROFS;
    if (info(ip)->bad)
        return -EUCLEAN;
    int extents = (info(ip)->raw.flags & EXTENTS_FL) != 0;
    if (zero_range && !extents)
        return -EOPNOTSUPP;
    if (off >= ip->size)
        return 0;
    uint64_t end = len > ip->size - off ? ip->size : off + len;
    int r = ext2_writeback_unl(ip);   /* (the lock held) */
    if (r < 0)
        return r;
    static const char zeros[4096];
    uint64_t bs = fs->bsize;
    /* whole blocks: [first, last); to the end of the file, its last block
       too (what follows the end in it holds nothing) */
    int to_eof = len >= ip->size - off;
    uint64_t first = (off + bs - 1) / bs, last = to_eof ? (ip->size + bs - 1) / bs : end / bs;
    /* the parts of blocks at the ends, where they are on the disk */
    uint64_t edges[2][2] = { { off, first * bs < end ? first * bs : end },
                             { last * bs > off ? last * bs : off, end } };
    for (int k = 0; k < 2; k++) {
        uint64_t lo = edges[k][0], hi = edges[k][1];
        if (lo >= hi || (k == 1 && first > last))
            continue;                   /* (inside one block: the first edge has it) */
        if (bmap(ip, (uint32_t)(lo / bs), 0)) {
            long w = write_range(ip, lo, zeros, hi - lo, 0);
            if (w < 0)
                return (int)w;
        }
    }
    if (first < last) {
        discard_op_begin(ip->sb);
        if (extents)
            r = ext_punch(ip, (uint32_t)first, (uint32_t)last);
        else
            free_range(ip, first, last);
        discard_op_end(ip);
        if (r < 0)
            return r;
    }
    for (uint64_t pg = off / PAGE_SIZE; pg * PAGE_SIZE < end && pg < ip->npages; pg++)
        if (ip->pages[pg]) {
            frame_free(ip->pages[pg]);
            ip->pages[pg] = 0;
            cached(ip, -1);
        }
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
typedef int (*dirent_fn)(struct ext2_fs *fs, struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev,
                         void *arg);

/* metadata_csum: a directory block ends in a 12-byte entry that holds
   no name, only the block's checksum */
#define DIR_TAIL 12
#define FT_CSUM  0xDE

/* the block ends in a checksum tail: the bytes say so, and the entries
   from the start stop just there (a hash tree's root or inner block runs
   to the end, and its last bytes may look like a tail: e2fsck -D's do) */
static int dir_has_tail(struct ext2_fs *fs, struct buf *b)
{
    struct ext2_dirent *t = (struct ext2_dirent *)(b->data + fs->bsize - DIR_TAIL);
    if (!(ld32(t->inode) == 0 && ld16(t->rec_len) == DIR_TAIL && t->name_len == 0 && t->file_type == FT_CSUM))
        return 0;
    uint32_t off = 0;
    while (off < fs->bsize - DIR_TAIL) {
        uint16_t rl = ld16(((struct ext2_dirent *)(b->data + off))->rec_len);
        if (rl < 12 || (rl & 3))
            return 1;                   /* (damaged: the walk refuses it) */
        off += rl;
    }
    return off == fs->bsize - DIR_TAIL;
}

static void dir_set_tail(struct ext2_fs *fs, struct buf *b)
{
    struct ext2_dirent *t = (struct ext2_dirent *)(b->data + fs->bsize - DIR_TAIL);
    memset(t, 0, DIR_TAIL);
    t->rec_len = dsk16(DIR_TAIL);
    t->file_type = FT_CSUM;
}

/* the bytes of a block that entries use */
static uint32_t dir_space(struct ext2_fs *fs)
{
    return fs->csum ? fs->bsize - DIR_TAIL : fs->bsize;
}

static void dir_csum(struct inode *dir, struct buf *b)
{
    struct ext2_fs *fs = dir->sb;
    if (fs->csum && dir_has_tail(fs, b))
        *(dle32 *)(b->data + fs->bsize - 4) =
            dsk32(crc32c(inode_seed(dir), b->data, fs->bsize - DIR_TAIL));
}

/* every entry from *lb's block on, *lb the block fn is in;
   -EUCLEAN when an entry is damaged (no entry after it is used) */
static int dir_walk_from(struct inode *dir, uint32_t *lbp, dirent_fn fn, void *arg)
{
    struct ext2_fs *fs = dir->sb;
    uint32_t nblocks = (uint32_t)(dir->size / fs->bsize);
    if (info(dir)->bad)
        return -EUCLEAN;
    for (; *lbp < nblocks; ++*lbp) {
        uint32_t pb = bmap(dir, *lbp, 0);
        if (!pb) {
            if (info(dir)->bad)
                return -EUCLEAN;
            continue;
        }
        struct buf *b = fsread(fs, pb);
        if (!b)
            return -EIO;
        uint32_t end = fs->csum && dir_has_tail(fs, b) ? fs->bsize - DIR_TAIL : fs->bsize;
        struct ext2_dirent *prev = 0;
        int r = 0;
        for (uint32_t off = 0; off < end;) {
            struct ext2_dirent *e = (struct ext2_dirent *)(b->data + off);
            if (!dirent_ok(fs, e, off, end)) {
                r = corrupt(fs, info(dir)->ino, "directory entry");
                break;
            }
            r = fn(fs, b, e, prev, arg);
            if (r)
                break;
            prev = e;
            off += ld16(e->rec_len);
        }
        if (b->dirty)
            dir_csum(dir, b);           /* a callback changed it */
        brelse(b);
        if (r)
            return r;
    }
    return 0;
}

static int dir_walk(struct inode *dir, dirent_fn fn, void *arg)
{
    uint32_t lb = 0;
    return dir_walk_from(dir, &lb, fn, arg);
}

/* before changing a directory: a hash tree index goes (we keep only the
   linear form), and with metadata_csum every block needs its tail -- the
   tree's blocks had another checksum instead */
static void dir_prepare(struct inode *dir)
{
    struct ext2_fs *fs = dir->sb;
    struct ext2_info *in = info(dir);
    if (!(in->raw.flags & INDEX_FL))
        return;
    in->raw.flags &= ~INDEX_FL;
    if (fs->csum) {
        uint32_t nblocks = (uint32_t)(dir->size / fs->bsize);
        for (uint32_t lb = 0; lb < nblocks; lb++) {
            uint32_t pb = bmap(dir, lb, 0);
            struct buf *b = pb ? fsread(fs, pb) : 0;
            if (!b)
                continue;
            if (!dir_has_tail(fs, b)) {
                /* shorten the block's last entry by the tail's 12 bytes */
                uint32_t off = 0;
                struct ext2_dirent *e = 0;
                while (off + 8 <= fs->bsize) {
                    e = (struct ext2_dirent *)(b->data + off);
                    if (ld16(e->rec_len) < 8 || off + ld16(e->rec_len) >= fs->bsize)
                        break;
                    off += ld16(e->rec_len);
                }
                if (e && off + ld16(e->rec_len) == fs->bsize &&
                    ld16(e->rec_len) >= DIR_TAIL + rec_need(e->name_len)) {
                    e->rec_len = dsk16((ld16(e->rec_len) - DIR_TAIL));
                    dir_set_tail(fs, b);
                    dir_csum(dir, b);
                    bdirty(b);
                }
            }
            brelse(b);
        }
    }
    inode_flush(dir);
}

struct find_arg {
    const char *name;
    size_t len;
    uint32_t ino;
    int remove;
};

static int find_fn(struct ext2_fs *fs, struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)fs;
    struct find_arg *a = arg;
    if (!ld32(e->inode) || e->name_len != a->len || memcmp(e->name, a->name, a->len) != 0)
        return 0;
    a->ino = ld32(e->inode);
    if (a->remove) {
        if (prev)
            prev->rec_len = dsk16((ld16(prev->rec_len) + ld16(e->rec_len)));
        else
            e->inode = dsk32(0);
        bdirty(b);
    }
    return 1;
}

/* the inode number of name in dir: 0 if not there, or -errno */
static long dir_find(struct inode *dir, const char *name, size_t len)
{
    struct find_arg a = { name, len, 0, 0 };
    int r = dir_walk(dir, find_fn, &a);
    return a.ino ? (long)a.ino : r;
}

static int lookup_held(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    struct ext2_fs *fs = dir->sb;
    long found = dir_find(dir, name, len);
    if (found < 0)
        return (int)found;
    if (!found)
        return -ENOENT;
    int err;
    struct inode *ip = iget_err(fs, (uint32_t)found, &err);
    if (!ip)
        return err;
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

static int dir_lookup(struct inode *dir, const char *name, size_t len, struct inode **out)
{
    ilock(dir);
    int r = lookup_held(dir, name, len, out);
    iunlock(dir);
    return r;
}

/* a place in a directory: a byte in it. Entries never move (one unlinked
   is joined to the one before it), so the first entry at or after the end
   of the last one given is the next, whatever went meanwhile */
struct list_arg {
    uint64_t pos;                       /* wanted from here; then the end of the one found */
    uint32_t lb;
    char *name;
    size_t n;
    uint64_t ino;
    uint32_t mode;
    int found;
};

static int list_fn(struct ext2_fs *fs, struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)prev;
    struct list_arg *a = arg;
    uint64_t at = (uint64_t)a->lb * fs->bsize + (uint64_t)((uint8_t *)e - (uint8_t *)b->data);
    if (!ld32(e->inode) || at < a->pos)
        return 0;
    if ((e->name_len == 1 && e->name[0] == '.') ||
        (e->name_len == 2 && e->name[0] == '.' && e->name[1] == '.'))
        return 0;                       /* getdents adds those itself */
    a->pos = at + ld16(e->rec_len);
    size_t k = e->name_len < a->n - 1 ? e->name_len : a->n - 1;
    memcpy(a->name, e->name, k);
    a->name[k] = 0;
    a->ino = ld32(e->inode);
    static const uint32_t modes[8] = { 0, S_IFREG, S_IFDIR, S_IFCHR, 0060000, S_IFIFO,
                                       S_IFSOCK, S_IFLNK };
    a->mode = fs->has_filetype && e->file_type < 8 ? modes[e->file_type] : 0;
    if (!a->mode) {
        struct inode *ip = iget(fs, ld32(e->inode));
        a->mode = ip ? ip->mode : 0;
    }
    a->found = 1;
    return 1;
}

static int dir_next(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino, uint32_t *mode)
{
    struct inode *dir = f->inode;
    struct ext2_fs *fs = dir->sb;
    if (*pos >= dir->size)
        return 0;
    struct list_arg a = { *pos, (uint32_t)(*pos / fs->bsize), name, n, 0, 0, 0 };
    ilock(dir);
    int r = dir_walk_from(dir, &a.lb, list_fn, &a);
    iunlock(dir);
    if (!a.found)
        return r < 0 ? r : 0;
    *pos = a.pos;
    *ino = a.ino;
    *mode = a.mode;
    return 1;
}

struct add_arg {
    const char *name;
    size_t len;
    uint32_t ino;
    uint8_t type;
    int done;
};

static void fill_entry(struct ext2_fs *fs, struct ext2_dirent *e, struct add_arg *a, uint16_t rec_len)
{
    e->inode = dsk32(a->ino);
    e->rec_len = dsk16(rec_len);
    e->name_len = (uint8_t)a->len;
    e->file_type = fs->has_filetype ? a->type : 0;
    memcpy(e->name, a->name, a->len);
}

static int add_fn(struct ext2_fs *fs, struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)prev;
    struct add_arg *a = arg;
    uint32_t need = rec_need((uint32_t)a->len);
    if (!ld32(e->inode) && ld16(e->rec_len) >= need) {
        fill_entry(fs, e, a, ld16(e->rec_len));
        a->done = 1;
    } else if (ld32(e->inode)) {
        uint32_t used = rec_need(e->name_len);
        if (ld16(e->rec_len) >= used + need) {
            struct ext2_dirent *n = (struct ext2_dirent *)((uint8_t *)e + used);
            fill_entry(fs, n, a, (uint16_t)(ld16(e->rec_len) - used));
            e->rec_len = dsk16(used);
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
    struct ext2_fs *fs = dir->sb;
    if (len > 255)
        return -ENAMETOOLONG;
    if (!dir->nlink)
        return -ENOENT;                 /* (removed, but someone is still in it: as Linux) */
    dir_prepare(dir);
    struct add_arg a = { name, len, ino, ftype(mode), 0 };
    int r = dir_walk(dir, add_fn, &a);
    if (r < 0)
        return r;
    if (!a.done) {
        /* a new block at the end */
        uint32_t lb = (uint32_t)(dir->size / fs->bsize);
        fs->unread = 0;
        uint32_t pb = bmap(dir, lb, 1);
        if (!pb)
            return no_space(fs);
        struct buf *b = fsread(fs, pb);
        if (!b)
            return -EIO;
        memset(b->data, 0, fs->bsize);
        fill_entry(fs, (struct ext2_dirent *)b->data, &a, (uint16_t)dir_space(fs));
        if (fs->csum)
            dir_set_tail(fs, b);
        dir->size += fs->bsize;
        dir_csum(dir, b);
        bdirty(b);
        brelse(b);
    }
    dir_changed(dir);
    return 0;
}

static int dir_remove(struct inode *dir, const char *name, size_t len)
{
    dir_prepare(dir);
    struct find_arg a = { name, len, 0, 1 };
    int r = dir_walk(dir, find_fn, &a);
    if (!a.ino)
        return r < 0 ? r : -ENOENT;
    dir_changed(dir);
    return 0;
}

static int empty_fn(struct ext2_fs *fs, struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)fs;
    (void)b;
    (void)prev;
    (void)arg;
    if (!ld32(e->inode))
        return 0;
    if ((e->name_len == 1 && e->name[0] == '.') ||
        (e->name_len == 2 && e->name[0] == '.' && e->name[1] == '.'))
        return 0;
    return 1;
}

/* 1: only "." and ".." in it; 0: more; or -EUCLEAN */
static int dir_empty(struct inode *dir)
{
    int r = dir_walk(dir, empty_fn, 0);
    return r < 0 ? r : r == 0;
}

/* point ".." of dir at parent */
static int dotdot_fn(struct ext2_fs *fs, struct buf *b, struct ext2_dirent *e, struct ext2_dirent *prev, void *arg)
{
    (void)fs;
    (void)prev;
    if (ld32(e->inode) && e->name_len == 2 && e->name[0] == '.' && e->name[1] == '.') {
        e->inode = dsk32(*(uint32_t *)arg);
        bdirty(b);
        return 1;
    }
    return 0;
}

/* ---- extended attributes ----
   Linux's layout: entries (a name index for the namespace, the rest of
   the name, where the value is, its hash) in the inode past its extra
   fields (after a magic word; value offsets from the first entry), and
   in a block of their own (i_file_acl: a header, the entries, the values
   at the block's end; a hash over the entries' hashes, and with
   metadata_csum a checksum). Here all of a file's attributes are read
   from both places, and written back to the inode when they fit there,
   else all to the block. A block shared by several inodes (Linux shares
   equal ones) is not written over: the file gets its own. Values kept in
   inodes of their own (ea_inode) are not read. */

#define EA_MAGIC       0xEA020000u
#define EA_HDR         32               /* the block's header */
#define EA_ENTRY       16               /* an entry before its name */
#define EA_MAX         128              /* attributes a file may have here */

struct ea_hdr {
    dle32 magic, refcount, blocks, hash, checksum, reserved[3];
};

struct ea_entry {
    uint8_t name_len, name_index;
    dle16 value_offs;
    dle32 value_inum, value_size, hash;
};

struct ea {
    uint8_t index, len;
    char name[256];                     /* without the namespace's prefix */
    uint32_t size, inum;
    uint8_t *value;
};

struct easet {
    int n;
    struct ea a[EA_MAX];
};

static const struct { uint8_t index; const char *prefix; } ea_spaces[] = {
    { 1, "user." }, { 2, "system.posix_acl_access" }, { 3, "system.posix_acl_default" },
    { 4, "trusted." }, { 6, "security." }, { 7, "system." },
};

/* a full name: its index and the rest; 0 for one not kept on the disk */
static int ea_index(const char *name, const char **rest)
{
    for (unsigned i = 0; i < sizeof ea_spaces / sizeof ea_spaces[0]; i++) {
        size_t n = strlen(ea_spaces[i].prefix);
        if (strncmp(name, ea_spaces[i].prefix, n) == 0 && (ea_spaces[i].index != 2 && ea_spaces[i].index != 3 ? 1 : !name[n])) {
            *rest = name + n;
            return ea_spaces[i].index;
        }
    }
    return 0;
}

static uint32_t ea_entry_size(uint32_t name_len)
{
    return (EA_ENTRY + name_len + 3) & ~3u;
}

static uint32_t ea_value_size(uint32_t size)
{
    return (size + 3) & ~3u;
}

/* an entry's hash: its name, then its value in 32-bit words */
static uint32_t ea_hash(const struct ea *e)
{
    uint32_t h = 0;
    for (uint32_t i = 0; i < e->len; i++)
        h = (h << 5) ^ (h >> 27) ^ (uint8_t)e->name[i];
    if (e->size && !e->inum) {
        for (uint32_t i = 0; i < ea_value_size(e->size) / 4; i++) {
            uint32_t w = 0;
            for (int k = 0; k < 4 && i * 4 + (uint32_t)k < e->size; k++)
                w |= (uint32_t)e->value[i * 4 + k] << (8 * k);
            h = (h << 16) ^ (h >> 16) ^ w;
        }
    }
    return h;
}

static void ea_free(struct easet *s)
{
    for (int i = 0; i < s->n; i++)
        kfree(s->a[i].value);
    s->n = 0;
}

/* the entries in [p, end): values at base + offset */
static int ea_parse(struct easet *s, uint8_t *p, uint8_t *end, uint8_t *base, uint8_t *limit)
{
    while (p + 4 <= end && ld32(*(dle32 *)p) != 0) {
        struct ea_entry *e = (struct ea_entry *)p;
        if (p + ea_entry_size(e->name_len) > end || s->n >= EA_MAX)
            return -EIO;
        struct ea *a = &s->a[s->n];
        a->index = e->name_index;
        a->len = e->name_len;
        memcpy(a->name, p + EA_ENTRY, e->name_len);
        a->name[e->name_len] = 0;
        a->size = ld32(e->value_size);
        a->inum = ld32(e->value_inum);
        a->value = kmalloc(a->size ? a->size : 1);
        if (!a->value)
            return -ENOMEM;
        if (!a->inum && a->size) {
            if (base + ld16(e->value_offs) + a->size > limit)
                return -EIO;
            memcpy(a->value, base + ld16(e->value_offs), a->size);
        }
        s->n++;
        p += ea_entry_size(e->name_len);
    }
    return 0;
}

/* the inode's own area for them: [*start, *end) on the disk, in buffer *bp */
static int ea_inode_area(struct inode *ip, struct buf **bp, uint8_t **start, uint8_t **end)
{
    struct ext2_fs *fs = ip->sb;
    *bp = 0;
    if (fs->inode_size <= 128)
        return 0;
    uint32_t blk, off;
    if (inode_loc(fs, info(ip)->ino, &blk, &off) < 0)
        return -EIO;
    struct buf *b = fsread(fs, blk);
    if (!b)
        return -EIO;
    uint8_t *d = b->data + off;
    uint32_t extra = ld16(*(dle16 *)(d + I_EXTRA_ISIZE));
    if (extra < 4 || 128 + extra + 4 > fs->inode_size || (extra & 3)) {
        brelse(b);
        return 0;
    }
    *bp = b;
    *start = d + 128 + extra;
    *end = d + fs->inode_size;
    return 0;
}

static void ea_block_csum(struct ext2_fs *fs, uint32_t blk, uint8_t *data)
{
    struct ea_hdr *h = (struct ea_hdr *)data;
    if (!fs->csum)
        return;
    uint64_t b64 = to_le64(blk);
    h->checksum = dsk32(0);
    h->checksum = dsk32(crc32c(crc32c(fs->seed, &b64, 8), data, fs->bsize));
}

/* all of a file's attributes */
static int ea_read(struct inode *ip, struct easet *s)
{
    struct ext2_fs *fs = ip->sb;
    s->n = 0;
    struct buf *b;
    uint8_t *start, *end;
    int r = ea_inode_area(ip, &b, &start, &end);
    if (r < 0)
        return r;
    if (b) {
        if (ld32(*(dle32 *)start) == EA_MAGIC)
            r = ea_parse(s, start + 4, end, start + 4, end);
        brelse(b);
        if (r < 0) {
            ea_free(s);
            return r;
        }
    }
    uint32_t acl = info(ip)->raw.file_acl;
    if (acl) {
        b = fsread(fs, acl);
        if (!b) {
            ea_free(s);
            return -EIO;
        }
        struct ea_hdr *h = (struct ea_hdr *)b->data;
        if (ld32(h->magic) == EA_MAGIC && ld32(h->blocks) == 1)
            r = ea_parse(s, b->data + EA_HDR, b->data + fs->bsize, b->data, b->data + fs->bsize);
        brelse(b);
        if (r < 0) {
            ea_free(s);
            return r;
        }
    }
    return 0;
}

/* the order Linux keeps them in a block: index, name length, name */
static int ea_before(const struct ea *x, const struct ea *y)
{
    if (x->index != y->index)
        return x->index < y->index;
    if (x->len != y->len)
        return x->len < y->len;
    return memcmp(x->name, y->name, x->len) < 0;
}

/* lay the entries out in [p, end), values at base + offset growing down
   from end; returns the block hash (0: an entry's hash is 0) */
static uint32_t ea_lay(struct easet *s, uint8_t *p, uint8_t *end, uint8_t *base)
{
    memset(p, 0, (size_t)(end - p));
    uint8_t *vend = end;
    uint32_t bh = 0;
    for (int i = 0; i < s->n; i++) {
        struct ea *a = &s->a[i];
        struct ea_entry *e = (struct ea_entry *)p;
        e->name_len = a->len;
        e->name_index = a->index;
        e->value_size = dsk32(a->size);
        if (a->size) {
            vend -= ea_value_size(a->size);
            memcpy(vend, a->value, a->size);
            e->value_offs = dsk16((uint32_t)(vend - base));
        }
        memcpy(p + EA_ENTRY, a->name, a->len);
        uint32_t eh = ea_hash(a);
        e->hash = dsk32(eh);
        bh = (bh << 16) ^ (bh >> 16) ^ eh;
        p += ea_entry_size(a->len);
    }
    return bh;
}

static uint32_t ea_space(struct easet *s)
{
    uint32_t n = 4;                     /* the end of the entries */
    for (int i = 0; i < s->n; i++)
        n += ea_entry_size(s->a[i].len) + ea_value_size(s->a[i].size);
    return n;
}

/* the inode lets go of its block */
static void ea_drop_block(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    struct ext2_info *in = info(ip);
    uint32_t acl = in->raw.file_acl;
    if (!acl)
        return;
    struct buf *b = fsread(fs, acl);
    struct ea_hdr *h = b ? (struct ea_hdr *)b->data : 0;
    if (h && ld32(h->magic) == EA_MAGIC && ld32(h->refcount) > 1) {
        h->refcount = dsk32(ld32(h->refcount) - 1);                  /* shared: the others keep it */
        ea_block_csum(fs, acl, b->data);
        bdirty(b);
    } else {
        free_block(fs, acl);
    }
    if (b)
        brelse(b);
    ip->blocks -= fs->bsize / 512;
    in->raw.file_acl = 0;
    *(dle16 *)(in->raw.osd2 + 2) = dsk16(0);       /* file_acl_high */
}

/* write the set back: in the inode if it all fits, else in a block */
static int ea_write(struct inode *ip, struct easet *s)
{
    struct ext2_fs *fs = ip->sb;
    for (int i = 0; i < s->n; i++)
        if (s->a[i].inum)
            return -EOPNOTSUPP;         /* (a value in an inode of its own) */
    for (int i = 1; i < s->n; i++)      /* sorted, as in a block */
        for (int j = i; j > 0 && ea_before(&s->a[j], &s->a[j - 1]); j--) {
            struct ea t = s->a[j];
            s->a[j] = s->a[j - 1];
            s->a[j - 1] = t;
        }
    struct buf *ib;
    uint8_t *start = 0, *end = 0;
    int r = ea_inode_area(ip, &ib, &start, &end);
    if (r < 0)
        return r;
    uint32_t need = ea_space(s);
    int in_inode = ib && need <= (uint32_t)(end - start) - 4;
    if (!in_inode && need + EA_HDR > fs->bsize) {
        if (ib)
            brelse(ib);
        return -ENOSPC;
    }
    struct ext2_info *in = info(ip);
    if (!in_inode && s->n) {
        /* the block: this file's own one, or a new one */
        uint32_t acl = in->raw.file_acl;
        struct buf *b = acl ? fsread(fs, acl) : 0;
        if (b && (ld32(((struct ea_hdr *)b->data)->refcount) > 1 ||
                  ld32(((struct ea_hdr *)b->data)->magic) != EA_MAGIC)) {
            brelse(b);
            b = 0;
            ea_drop_block(ip);
            acl = 0;
        }
        if (!b) {
            fs->unread = 0;
            acl = alloc_block(fs, fs->first_data_block + ino_group(fs, in->ino) * fs->bpg);
            if (!acl) {
                if (ib)
                    brelse(ib);
                return no_space(fs);
            }
            b = fszero(fs, acl);
            if (!b) {
                free_block(fs, acl);
                if (ib)
                    brelse(ib);
                return -EIO;
            }
            ip->blocks += fs->bsize / 512;
            in->raw.file_acl = acl;
        }
        struct ea_hdr *h = (struct ea_hdr *)b->data;
        memset(h, 0, EA_HDR);
        h->magic = dsk32(EA_MAGIC);
        h->refcount = dsk32(1);
        h->blocks = dsk32(1);
        h->hash = dsk32(ea_lay(s, b->data + EA_HDR, b->data + fs->bsize, b->data));
        for (int i = 0; i < s->n; i++)
            if (!ea_hash(&s->a[i]))
                h->hash = dsk32(0);
        ea_block_csum(fs, acl, b->data);
        bdirty(b);
        brelse(b);
    } else {
        ea_drop_block(ip);
    }
    if (ib) {
        memset(start, 0, (size_t)(end - start));
        if (in_inode && s->n) {
            *(dle32 *)start = dsk32(EA_MAGIC);
            ea_lay(s, start + 4, end, start + 4);
        }
        bdirty(ib);
        brelse(ib);
    }
    inode_flush(ip);                    /* (the inode's checksum covers the area) */
    return 0;
}

static int ea_find(struct easet *s, const char *name)
{
    const char *rest;
    int index = ea_index(name, &rest);
    for (int i = 0; i < s->n; i++)
        if (s->a[i].index == index && strlen(rest) == s->a[i].len &&
            memcmp(s->a[i].name, rest, s->a[i].len) == 0)
            return i;
    return -1;
}

/* POSIX ACLs on the disk (name index 2 and 3): version 1, then entries
   of tag and permission (16 bits each), with a 32-bit id only for a named
   user or group. The kernel's form is the xattr one (fs/acl.c): version 2,
   every entry with an id. The size of the xattr form of a disk one, or
   -EINVAL; with out, it is written there. */
static long acl_from_disk(const uint8_t *d, size_t n, uint8_t *out)
{
    if (n < 4 || (d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24) != 1)
        return -EINVAL;
    size_t at = 4, len = 4;
    if (out) {
        memset(out, 0, 4);
        out[0] = 2;
    }
    while (at < n) {
        if (at + 4 > n)
            return -EINVAL;
        uint16_t tag = (uint16_t)(d[at] | d[at + 1] << 8);
        int named = tag == ACL_USER || tag == ACL_GROUP;
        if (named && at + 8 > n)
            return -EINVAL;
        if (out) {
            memcpy(out + len, d + at, 4);
            if (named)
                memcpy(out + len + 4, d + at + 4, 4);
            else
                memset(out + len + 4, 0xFF, 4);
        }
        at += named ? 8 : 4;
        len += 8;
    }
    return (long)len;
}

/* the other way: the disk form of an xattr one (checked by fs/acl.c) into
   out (room for size bytes), its size */
static size_t acl_to_disk(const uint8_t *v, size_t size, uint8_t *out)
{
    memset(out, 0, 4);
    out[0] = 1;
    size_t len = 4;
    for (size_t at = 4; at + 8 <= size; at += 8) {
        uint16_t tag = (uint16_t)(v[at] | v[at + 1] << 8);
        int named = tag == ACL_USER || tag == ACL_GROUP;
        memcpy(out + len, v + at, named ? 8 : 4);
        len += named ? 8 : 4;
    }
    return len;
}

static long ext2_getxattr(struct inode *ip, const char *name, void *buf, size_t size)
{
    struct easet *s = kmalloc(sizeof *s);
    if (!s)
        return -ENOMEM;
    long r = ea_read(ip, s);
    if (r == 0) {
        int i = ea_find(s, name);
        if (i < 0)
            r = -ENODATA;
        else if (s->a[i].inum)
            r = -EOPNOTSUPP;
        else if (s->a[i].index == 2 || s->a[i].index == 3) {
            r = acl_from_disk(s->a[i].value, s->a[i].size, 0);
            if (r > 0 && size)
                r = (size_t)r > size ? -ERANGE : acl_from_disk(s->a[i].value, s->a[i].size, buf);
        } else if (size && s->a[i].size > size)
            r = -ERANGE;
        else {
            if (size)
                memcpy(buf, s->a[i].value, s->a[i].size);
            r = (long)s->a[i].size;
        }
        ea_free(s);
    }
    kfree(s);
    return r;
}

static int ext2_setxattr(struct inode *ip, const char *name, const void *val, size_t size, int flags)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->readonly)
        return -EROFS;
    const char *rest;
    int index = ea_index(name, &rest);
    if (!index || strlen(rest) > 255)
        return -EOPNOTSUPP;
    struct easet *s = kmalloc(sizeof *s);
    if (!s)
        return -ENOMEM;
    int r = ea_read(ip, s);
    if (r < 0) {
        kfree(s);
        return r;
    }
    int i = ea_find(s, name);
    if (!val) {
        if (i < 0)
            r = -ENODATA;
        else {
            kfree(s->a[i].value);
            s->a[i] = s->a[--s->n];
        }
    } else if (i >= 0 && (flags & XATTR_CREATE)) {
        r = -EEXIST;
    } else if (i < 0 && (flags & XATTR_REPLACE)) {
        r = -ENODATA;
    } else {
        if (i < 0) {
            if (s->n >= EA_MAX)
                r = -ENOSPC;
            else {
                i = s->n++;
                s->a[i].index = (uint8_t)index;
                s->a[i].len = (uint8_t)strlen(rest);
                memcpy(s->a[i].name, rest, s->a[i].len + 1);
                s->a[i].inum = 0;
                s->a[i].value = 0;
            }
        }
        if (r == 0) {
            uint8_t *v = kmalloc(size ? size : 1);
            if (!v)
                r = -ENOMEM;
            else if (index == 2 || index == 3) {
                size = acl_to_disk(val, size, v);
                kfree(s->a[i].value);
                s->a[i].value = v;
                s->a[i].size = (uint32_t)size;
            } else {
                memcpy(v, val, size);
                kfree(s->a[i].value);
                s->a[i].value = v;
                s->a[i].size = (uint32_t)size;
            }
        }
    }
    if (r == 0)
        r = ea_write(ip, s);
    ea_free(s);
    kfree(s);
    return r;
}

static long ext2_listxattr(struct inode *ip, char *buf, size_t size)
{
    struct easet *s = kmalloc(sizeof *s);
    if (!s)
        return -ENOMEM;
    long r = ea_read(ip, s);
    if (r < 0) {
        kfree(s);
        return r;
    }
    size_t len = 0;
    for (int i = 0; i < s->n && r == 0; i++) {
        const char *prefix = 0;
        for (unsigned k = 0; k < sizeof ea_spaces / sizeof ea_spaces[0]; k++)
            if (ea_spaces[k].index == s->a[i].index)
                prefix = ea_spaces[k].prefix;
        if (!prefix)
            continue;
        size_t pl = strlen(prefix), n = pl + s->a[i].len + 1;
        if (size) {
            if (len + n > size) {
                r = -ERANGE;
                break;
            }
            memcpy(buf + len, prefix, pl);
            memcpy(buf + len + pl, s->a[i].name, s->a[i].len);
            buf[len + n - 1] = 0;
        }
        len += n;
    }
    ea_free(s);
    kfree(s);
    return r < 0 ? r : (long)len;
}

/* ---- creating and removing ---- */

/* the inode's blocks and its number go back (nlink 0, no opens left) */
static void inode_delete(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    struct ext2_info *in = info(ip);
    if (in->deleted)
        return;
    in->deleted = 1;
    ip->pins++;                         /* (not freed by another while this sleeps) */
    int isdir = (ip->mode & S_IFMT) == S_IFDIR;
    int fast_link = (ip->mode & S_IFMT) == S_IFLNK && ip->size < 60 &&
                    in->raw.blocks == (in->raw.file_acl ? fs->bsize / 512 : 0);
    if (!fast_link && (ip->mode & S_IFMT) != S_IFCHR && (ip->mode & S_IFMT) != 0060000)
        free_from(ip, 0);
    ea_drop_block(ip);                  /* (its attributes' block) */
    cache_drop(ip, 0);
    ip->size = 0;
    touch(ip);
    in->raw.dtime = (uint32_t)ip->mtime;
    inode_flush(ip);
    if (in->ino < fs->icap)             /* (before its number is free: another takes it at once) */
        fs->icache[in->ino] = 0;
    in->gone = 1;
    free_inode_bit(fs, in->ino, isdir);
    ip->pins--;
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
    touch_c(ip);
    if (ip->nlink == 0 && ip->opens == 0)
        inode_delete(ip);
    else
        inode_flush(ip);
}

static int create_held(struct inode *dir, const char *name, size_t len, uint32_t mode,
                       uint32_t rdev, const char *link, struct inode **out)
{
    struct ext2_fs *fs = dir->sb;
    if (fs->readonly)
        return -EROFS;
    if (len > 255)
        return -ENAMETOOLONG;
    if (dir->nlink == 0)
        return -ENOENT;                 /* (removed while this waited for it) */
    int e = lookup_held(dir, name, len, out);
    if (e != -ENOENT)
        return e ? e : -EEXIST;         /* (made meanwhile) */
    int isdir = (mode & S_IFMT) == S_IFDIR;
    fs->unread = 0;
    uint32_t ino = alloc_inode(fs, ino_group(fs, info(dir)->ino), isdir);
    if (!ino)
        return no_space(fs);
    if (ino < fs->icap && fs->icache[ino])
        return corrupt(fs, ino, "inode bitmap");    /* free there, in use here */
    /* a fresh on-disk inode */
    uint32_t blk, off;
    if (inode_loc(fs, ino, &blk, &off) < 0)
        return -EIO;
    struct buf *b = fsread(fs, blk);
    if (!b)
        return -EIO;
    struct ext2_inode *r = (struct ext2_inode *)(b->data + off);
    uint32_t gen = to_le32(r->generation) + 1;
    memset(b->data + off, 0, fs->inode_size);    /* (set in the CPU's order, turned below) */
    r->mode = (uint16_t)mode;
    r->links = isdir ? 2 : 1;
    r->generation = gen;
    if (fs->inode_size >= 160)          /* the fields Linux keeps past 128 bytes */
        *(dle16 *)(b->data + off + I_EXTRA_ISIZE) = dsk16(32);
    /* ext4: data through an extent tree (a fast symlink keeps its text) */
    uint32_t type = mode & S_IFMT;
    if (fs->extents && (type == S_IFREG || type == S_IFDIR || (type == S_IFLNK && link && strlen(link) >= 60))) {
        r->flags |= EXTENTS_FL;
        struct ext_hdr *h = (struct ext_hdr *)r->block;
        h->magic = dsk16(EXT_MAGIC);
        h->max = dsk16(4);
    }
    uint32_t major = DEV_MAJOR(rdev), minor = DEV_MINOR(rdev);
    if ((mode & S_IFMT) == S_IFCHR || (mode & S_IFMT) == 0060000) {
        if (major < 256 && minor < 256)
            r->block[0] = dsk32((major << 8) | minor);
        else
            r->block[1] = dsk32(rdev);  /* (the same encoding: DEV) */
    }
    raw_swap(r);
    bdirty(b);
    brelse(b);
    struct inode *ip = iget(fs, ino);
    if (!ip)
        return -EIO;
    ip->rdev = rdev;
    fs_stamp(ip, FS_ATIME | FS_MTIME | FS_CTIME);   /* (made now: all three) */
    int err = 0;
    if (isdir) {
        /* "." and ".." in the first block */
        fs->unread = 0;
        uint32_t pb = bmap(ip, 0, 1);
        struct buf *db = pb ? fsread(fs, pb) : 0;
        if (!db) {
            err = no_space(fs);
        } else {
            memset(db->data, 0, fs->bsize);
            struct ext2_dirent *d = (struct ext2_dirent *)db->data;
            d->inode = dsk32(ino);
            d->rec_len = dsk16(12);
            d->name_len = 1;
            d->file_type = fs->has_filetype ? FT_DIR : 0;
            d->name[0] = '.';
            d = (struct ext2_dirent *)(db->data + 12);
            d->inode = dsk32(info(dir)->ino);
            d->rec_len = dsk16((dir_space(fs) - 12));
            d->name_len = 2;
            d->file_type = fs->has_filetype ? FT_DIR : 0;
            d->name[0] = d->name[1] = '.';
            if (fs->csum)
                dir_set_tail(fs, db);
            dir_csum(ip, db);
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
            long w = ext2_write(ip, 0, link, tl);
            if (w != (long)tl)
                err = w < 0 ? (int)w : -ENOSPC;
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
    return lookup_held(dir, name, len, out);    /* sets the name and parent */
}

static int ext2_create(struct inode *dir, const char *name, size_t len, uint32_t mode,
                       uint32_t rdev, const char *link, struct inode **out)
{
    ilock(dir);
    int r = create_held(dir, name, len, mode, rdev, link, out);
    iunlock(dir);
    return r;
}

static int rmdir_held(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    int r = dir_empty(ip);
    if (r <= 0)
        return r < 0 ? r : -ENOTEMPTY;
    r = dir_remove(dir, name, len);
    if (r < 0)
        return r;
    ip->nlink = 0;
    if (dir->nlink > 2)
        dir->nlink--;
    inode_flush(dir);
    if (ip->opens == 0)
        inode_delete(ip);
    else
        inode_flush(ip);
    return 0;
}

static int unlink_held(struct inode *dir, const char *name, size_t len, int isdir)
{
    struct ext2_fs *fs = dir->sb;
    if (fs->readonly)
        return -EROFS;
    struct inode *ip;
    int r = dir_lookup(dir, name, len, &ip);
    if (r < 0)
        return r;
    if (((ip->mode & S_IFMT) == S_IFDIR) != (isdir != 0))
        return isdir ? -ENOTDIR : -EISDIR;      /* (another took its name meanwhile) */
    if (isdir) {
        ilock(ip);                      /* (nothing made in it from here) */
        r = rmdir_held(dir, name, len, ip);
        iunlock(ip);
        return r;
    }
    r = dir_remove(dir, name, len);
    if (r < 0)
        return r;
    drop_link(ip);
    return 0;
}

static int ext2_unlink(struct inode *dir, const char *name, size_t len, int isdir)
{
    ilock(dir);
    int r = unlink_held(dir, name, len, isdir);
    iunlock(dir);
    return r;
}

static int link_held(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    struct ext2_fs *fs = dir->sb;
    if (fs->readonly)
        return -EROFS;
    if (ip->nlink >= 65000)
        return -EMLINK;
    struct inode *there;
    int r = lookup_held(dir, name, len, &there);
    if (r != -ENOENT)
        return r ? r : -EEXIST;         /* (made meanwhile) */
    if (dir->nlink == 0 || info(ip)->deleted)
        return -ENOENT;                 /* (removed meanwhile) */
    r = dir_add(dir, name, len, info(ip)->ino, ip->mode);
    if (r < 0)
        return r;
    ip->nlink++;
    touch_c(ip);
    inode_flush(ip);
    return 0;
}

static int ext2_link(struct inode *dir, const char *name, size_t len, struct inode *ip)
{
    ilock(dir);
    int r = link_held(dir, name, len, ip);
    iunlock(dir);
    return r;
}

/* is dir top, or below it? */
static int is_below(struct inode *dir, struct inode *top)
{
    for (int steps = 0; dir && steps < 4096; steps++) {
        if (dir == top)
            return 1;
        if (dir->parent == dir)
            break;
        dir = dir->parent;
    }
    return 0;
}

/* two directories' locks: the one above the other first, as a removal
   takes them. Which is above only a rename between directories changes:
   one at a time. */
static void dirs_lock(struct inode *a, struct inode *b)
{
    if (a != b) {
        elock(&((struct ext2_fs *)a->sb)->renames);
        if (is_below(a, b)) {
            struct inode *t = a;
            a = b, b = t;
        }
        ilock(a);
    }
    ilock(b);
}

static void dirs_unlock(struct inode *a, struct inode *b)
{
    iunlock(b);
    if (a != b) {
        iunlock(a);
        eunlock(&((struct ext2_fs *)a->sb)->renames);
    }
}

static int rename_held(struct inode *odir, const char *oname, size_t olen, struct inode *ndir,
                       const char *nname, size_t nlen)
{
    struct ext2_fs *fs = odir->sb;
    if (fs->readonly)
        return -EROFS;
    struct inode *ip, *t;
    int r = dir_lookup(odir, oname, olen, &ip);
    if (r < 0)
        return r;
    int isdir = (ip->mode & S_IFMT) == S_IFDIR;
    if (ndir->nlink == 0)
        return -ENOENT;                 /* (removed meanwhile) */
    if (isdir && is_below(ndir, ip))
        return -EINVAL;                 /* (moved there meanwhile) */
    if (dir_lookup(ndir, nname, nlen, &t) == 0) {
        if (t == ip)
            return 0;
        int tdir = (t->mode & S_IFMT) == S_IFDIR;
        if (isdir && !tdir)
            return -ENOTDIR;
        if (!isdir && tdir)
            return -EISDIR;
        if (tdir && (r = dir_empty(t)) <= 0)
            return r < 0 ? r : -ENOTEMPTY;
        r = unlink_held(ndir, nname, nlen, tdir);
        if (r < 0)
            return r;
    }
    r = dir_add(ndir, nname, nlen, info(ip)->ino, ip->mode);
    if (r < 0)
        return r;
    dir_remove(odir, oname, olen);
    if (isdir && odir != ndir) {
        uint32_t pino = info(ndir)->ino;
        ilock(ip);
        dir_prepare(ip);
        dir_walk(ip, dotdot_fn, &pino);
        iunlock(ip);
        odir->nlink--;
        ndir->nlink++;
        inode_flush(odir);
        inode_flush(ndir);
        ip->parent = ndir;
    }
    struct inode *again;
    dir_lookup(ndir, nname, nlen, &again);  /* the new name */
    touch_c(ip);
    inode_flush(ip);
    return 0;
}

static int ext2_rename(struct inode *odir, const char *oname, size_t olen, struct inode *ndir,
                       const char *nname, size_t nlen)
{
    dirs_lock(odir, ndir);
    int r = rename_held(odir, oname, olen, ndir, nname, nlen);
    dirs_unlock(odir, ndir);
    return r;
}

/* lseek's SEEK_DATA/SEEK_HOLE: blocks mapped are data, unmapped a hole
   (mapped writes put on the disk first, as for a punch) */
static int64_t ext2_seek_data(struct inode *ip, uint64_t off, int hole)
{
    struct ext2_fs *fs = ip->sb;
    ilock(ip);
    int64_t r = ext2_writeback_unl(ip);
    if (r >= 0) {
        uint64_t bs = fs->bsize, size = ip->size, n = off / bs, last = (size + bs - 1) / bs;
        for (; n < last; n++)
            if ((bmap(ip, (uint32_t)n, 0) != 0) != hole)
                break;
        uint64_t at = n * bs > off ? n * bs : off;
        r = at < size ? (int64_t)at : hole ? (int64_t)size : -ENXIO;
    }
    iunlock(ip);
    return r;
}

/* the extents mapped in [start, start + len): runs of blocks next to
   each other in the file and on the disk */
/* FITRIM: each group's free runs, under the allocation lock (nothing is
   handed out of the group while its disk is told, as ext4). Only blocks
   a file may hold (data_ok): a damaged bitmap never sends metadata to the
   disk. A group whose bitmap was never written (BLOCK_UNINIT) has nothing
   in it but its system zone: every other block of it is free, and it is
   not built (nothing is written to trim) */
static long ext2_trim(struct inode *ip, uint64_t start, uint64_t len, uint64_t minlen)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->readonly)
        return -EROFS;
    if (!fs->bdev->disk->discard)
        return -EOPNOTSUPP;
    discard_commit(fs);              /* (what was freed before: told first, written first) */
    uint64_t bs = fs->bsize, spb = bs / 512;
    uint64_t lo = start / bs, hi = len > (uint64_t)fs->blocks_count * bs ? fs->blocks_count : (start + len) / bs;
    uint64_t minb = minlen ? (minlen + bs - 1) / bs : 1;
    if (hi > fs->blocks_count)
        hi = fs->blocks_count;
    if (lo < fs->first_data_block)
        lo = fs->first_data_block;
    uint64_t told = 0;
    long err = 0;
    for (uint32_t g = 0; g < fs->ngroups && !err; g++) {
        uint64_t first = fs->first_data_block + (uint64_t)g * fs->bpg, n = group_blocks(fs, g);
        if (first + n <= lo || first >= hi)
            continue;
        elock(&fs->alloc);
        struct ext2_gd *gd;
        struct buf *gb = gd_get(fs, g, &gd);
        if (!gb) {
            eunlock(&fs->alloc);
            err = -EIO;
            break;
        }
        struct buf *bm = (ld16(gd->flags) & BG_BLOCK_UNINIT) ? 0 : fsread(fs, ld32(gd->block_bitmap));
        if (!bm && !(ld16(gd->flags) & BG_BLOCK_UNINIT)) {
            brelse(gb);
            eunlock(&fs->alloc);
            err = -EIO;
            break;
        }
        for (uint64_t bit = 0; bit < n && !err;) {
            uint64_t b = first + bit;
#define TRIM_FREE(k) ((!bm || !(bm->data[(k) / 8] & (1 << ((k) % 8)))) && data_ok(fs, first + (k)) && \
                      first + (k) >= lo && first + (k) < hi)
            if (!TRIM_FREE(bit)) {
                bit++;
                continue;
            }
            uint64_t e = bit + 1;
            while (e < n && TRIM_FREE(e))
                e++;
#undef TRIM_FREE
            if (e - bit >= minb) {
                int r = blk_discard(fs->bdev, b * spb, (e - bit) * spb);      /* (asleep, the group held) */
                if (r < 0)
                    err = r;
                else
                    told += (e - bit) * bs;
            }
            bit = e;
        }
        if (bm)
            brelse(bm);
        brelse(gb);
        eunlock(&fs->alloc);
    }
    return err && !told ? err : (long)told;
}

static long ext2_fiemap(struct inode *ip, uint64_t start, uint64_t len, struct fs_extent *out, uint32_t max,
                        int *last)
{
    struct ext2_fs *fs = ip->sb;
    ilock(ip);
    long r = ext2_writeback_unl(ip);
    *last = 0;
    if (r < 0) {
        iunlock(ip);
        return r;
    }
    uint64_t bs = fs->bsize, nblk = (ip->size + bs - 1) / bs, n = start / bs;
    uint64_t end = len > ip->size ? nblk : (start + len + bs - 1) / bs;
    if (end > nblk || start + len < start)
        end = nblk;
    uint32_t k = 0;
    for (; n < end; n++) {
        uint64_t p = bmap(ip, (uint32_t)n, 0);
        if (!p)
            continue;
        if (k && out[k - 1].logical + out[k - 1].length == n * bs &&
            out[k - 1].physical + out[k - 1].length == p * bs) {
            out[k - 1].length += bs;
            continue;
        }
        if (k == max)
            break;
        out[k].logical = n * bs;
        out[k].physical = p * bs;
        out[k].length = bs;
        k++;
    }
    if (n >= end) {                     /* (the last of the file's? none mapped after) */
        uint64_t m = end;
        while (m < nblk && !bmap(ip, (uint32_t)m, 0))
            m++;
        *last = m >= nblk;
    }
    iunlock(ip);
    return k;
}

/* a read: the atime, written back when it moved */
static void ext2_accessed(struct inode *ip, int strict)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->readonly)
        return;
    uint64_t a = ip->atime;
    uint32_t an = ip->atime_ns;
    fs_atime(ip, strict);
    if (ip->atime != a || ip->atime_ns != an)
        inode_flush(ip);
}

static void ext2_changed(struct inode *ip)
{
    struct ext2_fs *fs = ip->sb;
    if (!fs->readonly)
        inode_flush(ip);                /* (the ctime: stamped by fs_changed) */
}

static int ext2_getpage(struct inode *ip, uint64_t index, uint64_t *pa)
{
    ilock(ip);
    int r = ext2_getpage_unl(ip, index, pa);
    iunlock(ip);
    return r;
}

static int ext2_writeback(struct inode *ip)
{
    ilock(ip);
    int r = ext2_writeback_unl(ip);
    iunlock(ip);
    return r;
}

/* bdflush's: one page a shared mapping wrote */
static int ext2_writepage(struct inode *ip, uint64_t i)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->gone || fs->readonly)
        return 0;
    long r = 0;
    if (i < ip->npages && ip->pages[i] && i * PAGE_SIZE < ip->size) {     /* (write_range takes the inode's lock) */
        uint64_t n = ip->size - i * PAGE_SIZE < PAGE_SIZE ? ip->size - i * PAGE_SIZE : PAGE_SIZE;
        r = write_range(ip, i * PAGE_SIZE, P2V(ip->pages[i]), n, 0);
    }
    return r < 0 ? (int)r : 0;
}

static int ext2_truncate(struct inode *ip, uint64_t size)
{
    ilock(ip);
    int r = ext2_truncate_unl(ip, size);
    iunlock(ip);
    return r;
}

static int ext2_punch(struct inode *ip, uint64_t off, uint64_t len, int zero_range)
{
    ilock(ip);
    int r = ext2_punch_unl(ip, off, len, zero_range);
    iunlock(ip);
    return r;
}

static long ext2_resize(struct inode *ip, uint64_t want);

static struct fs_ops ext2_ops = {
    .tmpfile = 1,
    .create = ext2_create,
    .unlink = ext2_unlink,
    .link = ext2_link,
    .rename = ext2_rename,
    .read = ext2_read,
    .write = ext2_write,
    .truncate = ext2_truncate,
    .punch = ext2_punch,
    .getxattr = ext2_getxattr,
    .setxattr = ext2_setxattr,
    .listxattr = ext2_listxattr,
    .changed = ext2_changed,
    .accessed = ext2_accessed,
    .seek_data = ext2_seek_data,
    .fiemap = ext2_fiemap,
    .trim = ext2_trim,
    .resize = ext2_resize,
    .released = ext2_released,
    .getpage = ext2_getpage,
    .writeback = ext2_writeback,
    .writepage = ext2_writepage,
};

/* ---- mounting ---- */

/* written to while not cleanly unmounted (a crash, a power cut) or with
   errors: as Linux, said, and mounted all the same (e2fsck before a
   writable mount is the boot's job: the root is mounted read-only first) */
static void unclean_said(struct ext2_fs *fs)
{
    if (fs->was_unclean)
        kprintf("%s on %s: not cleanly unmounted or has errors; running e2fsck is recommended\n", fs->kind,
                fs->bdev->name);
}

static void sb_state(struct ext2_fs *fs, uint16_t state)
{
    if (fs->readonly)
        return;
    struct buf *b = fsread(fs, fs->sb_block);
    if (!b)
        return;
    /* mounted: not valid (an error mark kept); unmounted: as it was found,
       so a disk that was not clean stays so till e2fsck has looked */
    *(dle16 *)sb_field(fs, b, 58) = dsk16(state ? fs->mount_state : (uint16_t)(fs->mount_state & ~1u));
    if (state == 0)                     /* mounted: count it, stamp it */
        *(dle16 *)sb_field(fs, b, 52) = dsk16(ld16(*(dle16 *)sb_field(fs, b, 52)) + 1);
    extern uint64_t boot_epoch;
    *(dle32 *)sb_field(fs, b, state ? 48 : 44) = dsk32((uint32_t)(boot_epoch + ticks / HZ));
    sb_dirty(fs, b);
    brelse(b);
}

/* a mount that failed: the inodes it read, then the instance */
static void fs_free(struct ext2_fs *f)
{
    kfree(f->zones);
    for (uint32_t i = 0; i < f->icap; i++)
        if (f->icache[i]) {
            kfree(f->icache[i]->fsdata);
            kfree(f->icache[i]->link);
            kfree(f->icache[i]);
        }
    kfree(f->icache);
    kfree(f);
}

/* the system zone in order, overlapping and adjoining ranges joined
   (a heap sort: no recursion, nothing more to allocate) */
static void zone_sift(struct zone *z, uint32_t at, uint32_t n)
{
    for (;;) {
        uint32_t big = at, l = 2 * at + 1, r = l + 1;
        if (l < n && z[l].lo > z[big].lo)
            big = l;
        if (r < n && z[r].lo > z[big].lo)
            big = r;
        if (big == at)
            return;
        struct zone t = z[at];
        z[at] = z[big];
        z[big] = t;
        at = big;
    }
}

static void zones_sort(struct ext2_fs *f)
{
    struct zone *z = f->zones;
    uint32_t n = f->nzones;
    for (uint32_t i = n / 2; i-- > 0;)
        zone_sift(z, i, n);
    for (uint32_t end = n; end > 1; end--) {
        struct zone t = z[0];
        z[0] = z[end - 1];
        z[end - 1] = t;
        zone_sift(z, 0, end - 1);
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (k && z[i].lo <= z[k - 1].hi) {
            if (z[i].hi > z[k - 1].hi)
                z[k - 1].hi = z[i].hi;
        } else {
            z[k++] = z[i];
        }
    }
    f->nzones = k;
}

/* mount d's ext2 filesystem: the instance in *out, its root inode in *root */
/* the filesystems mounted (never freed: an unmounted one is gone) */
#define EXT2_MOUNTS 32
static struct ext2_fs *mounted[EXT2_MOUNTS];

/* out of memory (ticket 0110, mm/oom.c): cached pages nothing maps, of
   files nobody else is in (their lock free, or the caller's: a page being
   added to the file, memcg.c), given back, up to want; how many.
   They are clean: writes go to the disk and the page together, and a
   shared writable mapping's changes are written back when it goes (vma.c);
   a later fault reads them again. */
/* a filesystem mounted from a device of disk other than d (a raw
   device's I/O then goes around the block cache: blkdev.c) */
int ext2_on_disk(struct blkdev *disk, struct blkdev *d)
{
    for (int m = 0; m < EXT2_MOUNTS; m++)
        if (mounted[m] && !mounted[m]->gone && mounted[m]->bdev->disk == disk && mounted[m]->bdev != d)
            return 1;
    return 0;
}

/* A clock: the hand goes on where it stopped last, file by file; a file
   read or mapped again since it passed is passed by once (pass 0), then
   anyone's (pass 1), then those of cgroups at their memory.low too (pass
   2; memory.min never). A file read once, a copy's, goes before one that
   many compilers include. */
static int hand_m;                      /* mounted[]'s index, */
static uint32_t hand_i;                 /* the inode, */
static uint64_t hand_k;                 /* and its page */

uint64_t ext2_reclaim(uint64_t want, struct memcg *of)
{
    uint64_t n = 0;
    if (!ext2_cached)
        return 0;
    memcg_reclaim_start();
    for (int pass = 0; pass < 3 && n < want; pass++) {
        int m = hand_m;
        uint32_t i = hand_i;
        uint64_t k = hand_k;
        /* (once round: the hand's filesystem from there, the others, and its beginning) */
        for (int s = 0; s <= EXT2_MOUNTS; s++, m = (m + 1) % EXT2_MOUNTS, i = 0, k = 0) {
            struct ext2_fs *fs = mounted[m];
            if (!fs || fs->gone)
                continue;
            uint32_t end = s == EXT2_MOUNTS && hand_i < fs->icap ? hand_i + 1 : fs->icap;
            for (; i < end; i++, k = 0) {
                struct inode *ip = fs->icache[i];
                if (!ip || !ip->pages || !info(ip)->ncached || (info(ip)->lock.holder && info(ip)->lock.holder != current))
                    continue;
                if (pass == 0 && info(ip)->used) {
                    info(ip)->used = 0;
                    continue;
                }
                for (; k < ip->npages && info(ip)->ncached; k++) {
                    if (n >= want) {
                        hand_m = m;
                        hand_i = i;
                        hand_k = k;
                        return n;
                    }
                    if (ip->pages[k] && frame_refs(ip->pages[k]) == 1 && !fs_page_mdirty(ip, k) &&  /* (a mapping's write not yet out: kept) */
                        (!MEMCG ? !of : memcg_reclaimable(of, ip->pages[k], pass == 2))) {
                        frame_free(ip->pages[k]);
                        ip->pages[k] = 0;
                        cached(ip, -1);
                        n++;
                    }
                }
            }
        }
    }
    return n;
}

/* the cache's keeper: woken by the allocator below frames_low (pmm.c), it
   gives pages back up to a quarter above, so that what cannot reclaim for
   itself finds memory free */
static int keeper_on;
static uint64_t keeper_next;

void ext2_cache_low(void)
{
    if (ext2_cached && !keeper_on && ticks >= keeper_next) {
        keeper_on = 1;
        wakeup(&keeper_on);
    }
}

static void keeper_main(void *arg)
{
    (void)arg;
    for (;;) {
        while (!keeper_on)
            sleep_nointr(&keeper_on);
        while (frames_free() < frames_low + frames_low / 4) {
            if (!ext2_reclaim(256, 0)) {
                keeper_next = ticks + HZ / 4;   /* (all of it mapped: no use asking at every page) */
                break;
            }
            yield();
        }
        keeper_on = 0;
    }
}

static void keeper_start(void)
{
    static struct proc *keeper;
    if (keeper || frames_total() * PAGE_SIZE < FILL_MIN_RAM)
        return;
    keeper = kthread_create(keeper_main, 0, "kcached", 0);
    if (keeper)
        frames_low = frames_total() / 16;
}

/* the system zone from the descriptors (mount, and after a resize): a new
   array, put in place whole (a reader of the old one never sleeps in it) */
static int zones_build(struct ext2_fs *f)
{
    struct zone *zs;
    if ((uint64_t)f->ngroups * 4 * sizeof *zs > 64ull << 20 || !(zs = kmalloc((uint64_t)f->ngroups * 4 * sizeof *zs)))
        return -ENOMEM;
    uint32_t gdt = (f->ngroups * f->desc_size + f->bsize - 1) / f->bsize, n = 0;
    for (uint32_t g = 0; g < f->ngroups; g++) {
        struct ext2_gd *gd;
        struct buf *gb = gd_get(f, g, &gd);
        if (!gb) {
            kfree(zs);
            return f->complained ? -EUCLEAN : -EIO;
        }
        uint32_t first = f->first_data_block + g * f->bpg;
        if (has_super(f, g))
            zs[n++] = (struct zone){ g ? first : 0, first + 1 + gdt + f->reserved_gdt };
        zs[n++] = (struct zone){ ld32(gd->block_bitmap), ld32(gd->block_bitmap) + 1 };
        zs[n++] = (struct zone){ ld32(gd->inode_bitmap), ld32(gd->inode_bitmap) + 1 };
        zs[n++] = (struct zone){ ld32(gd->inode_table), ld32(gd->inode_table) + f->itable_blocks };
        brelse(gb);
    }
    struct zone *old = f->zones;
    f->zones = zs;
    f->nzones = n;
    zones_sort(f);
    kfree(old);
    return 0;
}

/* ---- online resize: EXT4_IOC_RESIZE_FS (resize2fs, systemd-growfs) ----
   Growing only, as Linux (shrinking is resize2fs's, unmounted). Under the
   allocation lock: nothing is handed out meanwhile. In this order, each
   step on the disk before the next (a power cut in between leaves the old
   filesystem whole; e2fsck finds at worst unused blocks past its end):
   1. the last group's new blocks, then each new group: its bitmaps (and
      inode table zeroed, for ext2/3 without uninit_bg), its descriptor;
      with a superblock copy, the copy's reserved descriptor blocks, listed
      in the resize inode (7) as mke2fs lists them;
   2. a descriptor block more: the first reserved one becomes it (and its
      copies in each group with a superblock), as Linux's add_new_gdb;
   3. the superblock's counts, then every copy of it and the descriptors.
   A new group's metadata is at its own start (flex_bg allows anywhere).
   What we do not do is refused: no reserved descriptor block left, or none
   at all (Linux converts to meta_bg then, which we do not mount): EOPNOTSUPP;
   2^32 blocks or more: EFBIG. */
#define COMPAT_RESIZE_INODE 0x0010
#define RESIZE_INO          7

static void bit_set(uint8_t *m, uint32_t i) { m[i / 8] |= (uint8_t)(1 << (i % 8)); }

/* the resize inode's i_blocks (512-byte units): its double indirect block,
   each reserved descriptor block (an indirect block for its copies) and the
   copies in every group with a superblock after group 0 */
static int resize_inode_fix(struct ext2_fs *fs, uint32_t ngroups, uint32_t reserved, uint32_t drop_at)
{
    uint32_t blk, off, copies = 0;
    for (uint32_t g = 1; g < ngroups; g++)
        copies += has_super(fs, g);
    if (inode_loc(fs, RESIZE_INO, &blk, &off) < 0)
        return -EIO;
    struct buf *b = fsread(fs, blk);
    if (!b)
        return -EIO;
    struct ext2_inode *r = (struct ext2_inode *)(b->data + off);
    uint32_t dind = ld32(r->block[13]);
    if (drop_at != ~0u) {               /* the reserved block that became a descriptor block: out of the list */
        struct buf *db = dind && block_ok(fs, dind) ? fsread(fs, dind) : 0;
        if (!db) {
            brelse(b);
            return corrupt(fs, RESIZE_INO, "resize inode");
        }
        ((dle32 *)db->data)[drop_at % (fs->bsize / 4)] = dsk32(0);
        bdirty(db);
        brelse(db);
    }
    uint64_t n = ((uint64_t)(dind != 0) + (uint64_t)reserved * (1 + copies)) * (fs->bsize / 512);
    r->blocks = to_le32((uint32_t)n);
    *(dle16 *)(r->osd2 + OSD2_BLOCKS_HI) = dsk16((uint32_t)(n >> 32));
    inode_csum(fs, RESIZE_INO, b->data + off);
    bdirty(b);
    brelse(b);
    return 0;
}

static long ext2_resize(struct inode *ip, uint64_t want)
{
    struct ext2_fs *fs = ip->sb;
    if (fs->readonly || fs->gone)
        return -EROFS;
    if (want < fs->blocks_count) {
        kprintf("%s: can't shrink a mounted filesystem (%u to %llu blocks)\n", fs->kind, fs->blocks_count,
                (unsigned long long)want);
        return -EINVAL;
    }
    if (want >= 0xFFFFFFFFull)
        return -EFBIG;
    if (want * (fs->bsize / 512) > fs->bdev->sectors)
        return -ENOSPC;                 /* (past the device's end: Linux can't read the last block) */
    elock(&fs->alloc);
    uint32_t bs = fs->bsize, per = bs / fs->desc_size, fdb = fs->first_data_block;
    uint32_t oldn = fs->blocks_count, oldg = fs->ngroups, newn = (uint32_t)want;
    uint32_t gdt_old = (oldg + per - 1) / per;
    uint32_t newg = (newn - fdb + fs->bpg - 1) / fs->bpg;
    long err = 0;
    /* a last group too small for its own metadata and some data: left out */
    for (;;) {
        if (newg <= oldg)
            break;
        uint32_t gdt = (newg + per - 1) / per, last = newn - fdb - (newg - 1) * fs->bpg;
        uint32_t over = (has_super(fs, newg - 1) ? 1 + gdt + fs->reserved_gdt - (gdt - gdt_old) : 0) + 2 + fs->itable_blocks;
        if (last >= over + 50)
            break;
        newg--;
        newn = fdb + newg * fs->bpg;
    }
    if (newg < oldg || newn <= oldn) {  /* (the old last group's room, not more) */
        newg = oldg;
        uint32_t room = fdb + oldg * fs->bpg;
        newn = (uint32_t)want < room ? (uint32_t)want : room;
    }
    if (newn == oldn) {
        eunlock(&fs->alloc);
        return 0;
    }
    uint32_t gdt_new = (newg + per - 1) / per, more = gdt_new - gdt_old;
    struct buf *sbb = fsread(fs, fs->sb_block);
    if (!sbb) {
        eunlock(&fs->alloc);
        return -EIO;
    }
    int rinode = (ld32(*(dle32 *)sb_field(fs, sbb, 0x5C)) & COMPAT_RESIZE_INODE) && fs->reserved_gdt;
    brelse(sbb);
    if (more && (!rinode || more > fs->reserved_gdt)) {
        eunlock(&fs->alloc);
        kprintf("%s: no reserved descriptor blocks left to grow past %u groups (meta_bg not supported)\n",
                fs->kind, gdt_old * per);
        return -EOPNOTSUPP;
    }
    uint32_t resv_new = fs->reserved_gdt - more;
    uint64_t added = 0;
    /* 1a. the old last group: up to its new end */
    {
        uint32_t g = oldg - 1, first = fdb + g * fs->bpg;
        uint32_t was = oldn - first, now = (newn - first < fs->bpg ? newn - first : fs->bpg);
        if (now > was) {
            struct ext2_gd *gd;
            struct buf *gb = gd_get(fs, g, &gd);
            if (!gb) {
                err = -EIO;
                goto out;
            }
            if (!(ld16(gd->flags) & BG_BLOCK_UNINIT)) {
                struct buf *bm = fsread(fs, ld32(gd->block_bitmap));
                if (!bm) {
                    brelse(gb);
                    err = -EIO;
                    goto out;
                }
                for (uint32_t i = was; i < now; i++)
                    bm->data[i / 8] &= (uint8_t)~(1 << (i % 8));
                bitmap_csum(fs, gd, bm, 0);
                bdirty(bm);
                brelse(bm);
            }
            gd->free_blocks = dsk16(ld16(gd->free_blocks) + (now - was));
            gd_dirty(fs, gb, g, gd);
            brelse(gb);
            added += now - was;
        }
    }
    /* 1b. the new groups: their descriptors go in the primary descriptor
       blocks, a new block of them in what was the first reserved one */
    for (uint32_t k = gdt_old; k < gdt_new; k++) {
        struct buf *nb = fszero(fs, fs->gdt_block + k);
        if (!nb) {
            err = -EIO;
            goto out;
        }
        bdirty(nb);
        brelse(nb);
    }
    fs->ngroups = newg;                 /* (gd_get takes them now; nothing allocates: the lock is held) */
    for (uint32_t g = oldg; g < newg && !err; g++) {
        uint32_t first = fdb + g * fs->bpg, n = (g == newg - 1) ? newn - first : fs->bpg;
        uint32_t meta = has_super(fs, g) ? 1 + gdt_new + resv_new : 0;
        uint32_t bb = first + meta, ib = bb + 1, it = ib + 1, used = meta + 2 + fs->itable_blocks;
        struct buf *bm = fszero(fs, bb), *im = fszero(fs, ib);
        if (!bm || !im) {
            if (bm) brelse(bm);
            if (im) brelse(im);
            err = -EIO;
            break;
        }
        for (uint32_t i = 0; i < used; i++)
            bit_set(bm->data, i);
        for (uint32_t i = n; i < bs * 8; i++)
            bit_set(bm->data, i);
        for (uint32_t i = fs->ipg; i < bs * 8; i++)
            bit_set(im->data, i);
        int lazy = fs->csum || fs->gdt_csum;
        if (!lazy)
            for (uint32_t i = 0; i < fs->itable_blocks && !err; i++) {
                struct buf *z = fszero(fs, it + i);
                if (!z)
                    err = -EIO;
                else {
                    bdirty(z);
                    brelse(z);
                }
            }
        uint32_t per_blk = bs / fs->desc_size;
        struct buf *gb = fsread(fs, fs->gdt_block + g / per_blk);
        if (!gb || err) {
            if (gb) brelse(gb);
            brelse(bm);
            brelse(im);
            err = err ? err : -EIO;
            break;
        }
        struct ext2_gd *gd = (struct ext2_gd *)(gb->data + (g % per_blk) * fs->desc_size);
        memset(gd, 0, fs->desc_size);
        gd->block_bitmap = dsk32(bb);
        gd->inode_bitmap = dsk32(ib);
        gd->inode_table = dsk32(it);
        gd->free_blocks = dsk16(n - used);
        gd->free_inodes = dsk16(fs->ipg);
        gd->flags = dsk16(lazy ? BG_INODE_UNINIT : 0);    /* (no flags without uninit_bg, as mke2fs) */
        if (lazy)
            gd->itable_unused = dsk16(fs->ipg);
        bitmap_csum(fs, gd, bm, 0);
        bitmap_csum(fs, gd, im, 1);
        bdirty(bm);
        bdirty(im);
        brelse(bm);
        brelse(im);
        gd_dirty(fs, gb, g, gd);
        brelse(gb);
        /* a superblock copy here: its reserved descriptor blocks, listed in
           each primary reserved block (their indirect block), as mke2fs */
        if (meta && rinode) {
            uint32_t idx = 0;
            for (uint32_t j = 1; j < g; j++)
                idx += has_super(fs, j);
            for (uint32_t i = 0; i < resv_new && !err; i++) {
                uint32_t pblk = fs->gdt_block + gdt_new + i;
                struct buf *z = fszero(fs, first + 1 + gdt_new + i), *ind = fsread(fs, pblk);
                if (!z || !ind)
                    err = -EIO;
                else if (idx < bs / 4)
                    ((dle32 *)ind->data)[idx] = dsk32(first + 1 + gdt_new + i);
                if (z) { bdirty(z); brelse(z); }
                if (ind) { bdirty(ind); brelse(ind); }
            }
        }
        added += n - used;
    }
    if (!err)
        err = bsync_dev(fs->bdev);
    if (err) {
        fs->ngroups = oldg;             /* (the superblock still says the old size: the new groups are not there) */
        goto out;
    }
    /* 2. the reserved blocks that became descriptor blocks: out of the resize inode */
    if (rinode)
        for (uint32_t k = gdt_old; k < gdt_new && !err; k++)
            err = resize_inode_fix(fs, newg, fs->reserved_gdt - (k - gdt_old) - 1, k);
    if (rinode && !err)
        err = resize_inode_fix(fs, newg, resv_new, ~0u);
    /* 3. the superblock */
    sbb = err ? 0 : fsread(fs, fs->sb_block);
    if (!sbb) {
        err = err ? err : -EIO;
        fs->ngroups = oldg;
        goto out;
    }
    uint32_t addi = (newg - oldg) * fs->ipg;
    uint64_t rb = ld32(*(dle32 *)sb_field(fs, sbb, 8));
    *(dle32 *)sb_field(fs, sbb, 0) = dsk32(fs->inodes_count + addi);
    *(dle32 *)sb_field(fs, sbb, 4) = dsk32(newn);
    *(dle32 *)sb_field(fs, sbb, 8) = dsk32((uint32_t)(rb * newn / oldn));
    *(dle32 *)sb_field(fs, sbb, 12) = dsk32(ld32(*(dle32 *)sb_field(fs, sbb, 12)) + (uint32_t)added);
    *(dle32 *)sb_field(fs, sbb, 16) = dsk32(ld32(*(dle32 *)sb_field(fs, sbb, 16)) + addi);
    *(dle16 *)sb_field(fs, sbb, 0xCE) = dsk16(resv_new);
    sb_dirty(fs, sbb);
    fs->blocks_count = newn;
    fs->inodes_count += addi;
    fs->reserved_gdt = resv_new;
    fs->meta_end = fs->gdt_block + gdt_new;
    /* the copies: superblock (its group's number in it) and descriptors */
    for (uint32_t g = 1; g < newg && !err; g++) {
        if (!has_super(fs, g))
            continue;
        uint32_t first = fdb + g * fs->bpg;
        struct buf *c = fszero(fs, first);
        if (!c) {
            err = -EIO;
            break;
        }
        memcpy(c->data, sb_field(fs, sbb, 0), 1024);
        *(dle16 *)(c->data + 0x5A) = dsk16(g);
        if (fs->csum)
            *(dle32 *)(c->data + 0x3FC) = dsk32(crc32c(0xFFFFFFFFu, c->data, 0x3FC));
        bdirty(c);
        brelse(c);
        for (uint32_t k = 0; k < gdt_new && !err; k++) {
            struct buf *src = fsread(fs, fs->gdt_block + k), *dst = src ? fszero(fs, first + 1 + k) : 0;
            if (!dst)
                err = -EIO;
            else {
                memcpy(dst->data, src->data, bs);
                bdirty(dst);
                brelse(dst);
            }
            if (src)
                brelse(src);
        }
    }
    brelse(sbb);
    if (!err)
        err = zones_build(fs);
    int e2 = bsync_dev(fs->bdev);
    err = err ? err : e2;
    if (!err)
        kprintf("%s: %s resized: %u to %u blocks (%u groups)\n", fs->kind, fs->bdev->name, oldn, newn, newg);
out:
    eunlock(&fs->alloc);
    return err;
}

int ext2_mount(struct blkdev *d, int readonly, struct ext2_fs **out, struct inode **root)
{
    uint8_t *sb = kmalloc(1024);
    if (!sb)
        return -ENOMEM;
    if (blk_io(d, 2, sb, 2, 0) < 0) {
        kfree(sb);
        return -EIO;
    }
    uint32_t magic = ld16(*(dle16 *)(sb + 56));
    uint32_t log = ld32(*(dle32 *)(sb + 24));
    uint32_t rev = ld32(*(dle32 *)(sb + 76));
    uint32_t compat = rev ? ld32(*(dle32 *)(sb + 92)) : 0;
    uint32_t incompat = rev ? ld32(*(dle32 *)(sb + 96)) : 0;
    uint32_t ro_compat = rev ? ld32(*(dle32 *)(sb + 100)) : 0;
    if (magic != EXT2_MAGIC || log > 2) {
        kfree(sb);
        return -EINVAL;
    }
    if (incompat & ~INCOMPAT_KNOWN) {
        kprintf("ext4: unsupported features %#x (meta_bg, inline_data, encryption...)\n",
                incompat & ~INCOMPAT_KNOWN);
        kfree(sb);
        return -EINVAL;
    }
    if ((incompat & INCOMPAT_64BIT) && ld32(*(dle32 *)(sb + 0x150))) {
        kprintf("ext4: 2^32 blocks or more are not supported\n");
        kfree(sb);
        return -EINVAL;
    }
    struct ext2_fs *f = kzalloc(sizeof *f);
    if (!f) {
        kfree(sb);
        return -ENOMEM;
    }
    f->bsize = 1024u << log;
    f->inodes_count = ld32(*(dle32 *)(sb + 0));
    f->blocks_count = ld32(*(dle32 *)(sb + 4));
    f->first_data_block = ld32(*(dle32 *)(sb + 20));
    f->bpg = ld32(*(dle32 *)(sb + 32));
    f->ipg = ld32(*(dle32 *)(sb + 40));
    f->inode_size = rev ? ld16(*(dle16 *)(sb + 88)) : 128;
    f->first_ino = rev ? ld32(*(dle32 *)(sb + 84)) : 11;
    f->has_filetype = (incompat & INCOMPAT_FILETYPE) != 0;
    f->extents = (incompat & INCOMPAT_EXTENTS) != 0;
    f->csum = (ro_compat & RO_METADATA_CSUM) != 0;
    f->gdt_csum = !f->csum && (ro_compat & RO_GDT_CSUM);
    f->sparse = (ro_compat & RO_SPARSE_SUPER) != 0;
    f->huge_file = (ro_compat & RO_HUGE_FILE) != 0;
    f->desc_size = (incompat & INCOMPAT_64BIT) ? ld16(*(dle16 *)(sb + 0xFE)) : 32;
    f->reserved_gdt = ld16(*(dle16 *)(sb + 0xCE));
    memcpy(f->uuid, sb + 0x68, 16);
    const char *why = 0;
    if (ro_compat & ~RO_KNOWN)
        why = "features";
    else if (incompat & INCOMPAT_RECOVER)
        why = "the journal needs recovery";
    if (!why && d->readonly)
        why = "the disk is read-only";
    f->ro_why = why;
    f->readonly = readonly || why;
    f->mount_state = ld16(*(dle16 *)(sb + 0x3A));
    f->was_unclean = !(f->mount_state & 1) || (f->mount_state & 2);
    if (f->csum)
        f->seed = (incompat & INCOMPAT_CSUM_SEED) ? ld32(*(dle32 *)(sb + 0x270))
                                                 : crc32c(0xFFFFFFFFu, f->uuid, 16);
    f->kind = f->extents || f->csum || f->desc_size > 32 ? "ext4"
            : (compat & COMPAT_JOURNAL) ? "ext3" : "ext2";
    kfree(sb);
    const char *bad = sb_check(f, d->sectors);
    if (bad) {
        kprintf("%s: damaged superblock (%s): refused\n", f->kind, bad);
        kfree(f);
        return -EUCLEAN;
    }
    f->ngroups = (f->blocks_count - f->first_data_block + f->bpg - 1) / f->bpg;
    f->sb_block = f->bsize == 1024 ? 1 : 0;
    f->sb_off = f->bsize == 1024 ? 0 : 1024;
    f->gdt_block = f->first_data_block + 1;
    f->meta_end = f->gdt_block + (f->ngroups * f->desc_size + f->bsize - 1) / f->bsize;
    f->itable_blocks = (f->ipg * f->inode_size + f->bsize - 1) / f->bsize;
    f->bdev = d;
    f->dev = d->rdev;                   /* st_dev: the device's number */
    keeper_start();
    int r = bcache_init(d, f->bsize);
    if (r < 0) {
        kfree(f);
        return r;
    }
    r = zones_build(f);
    if (r < 0) {
        kfree(f);
        return r;
    }
    struct inode *ip = iget_err(f, ROOT_INO, &r);
    if (!ip || (ip->mode & S_IFMT) != S_IFDIR) {
        if (ip)
            r = corrupt(f, ROOT_INO, "root directory");
        fs_free(f);
        return r;
    }
    f->root = ip;
    if (!f->readonly)
        unclean_said(f);
    sb_state(f, 0);
    bsync_dev(d);
    if (why && !readonly)
        kprintf("%s: read-only (%s; ro_compat %#x)\n", f->kind, why, ro_compat);
    for (int m = 0; m < EXT2_MOUNTS; m++)
        if (!mounted[m] || mounted[m]->gone) {
            mounted[m] = f;             /* (a gone one's place reused: it is never freed, and reclaims nothing) */
            break;
        }
    *out = f;
    *root = ip;
    return 0;
}

const char *ext2_kind(struct ext2_fs *fs)
{
    return fs->kind;
}

/* -o discard, nodiscard: only on a disk that can be told (else EOPNOTSUPP, as
   ext4 warns and goes on: here the mount fails, so nobody thinks it is on) */
int ext2_set_discard(struct ext2_fs *fs, int on)
{
    if (on && !fs->bdev->disk->discard)
        return -EOPNOTSUPP;
    if (!on)
        discard_commit(fs);
    fs->discard = on;
    return 0;
}

int ext2_discard(struct ext2_fs *fs)
{
    return fs->discard;
}

/* fsync's and sync's: every mount's queue told (its blocks are written now) */
void ext2_discard_commit_all(void)
{
    for (int m = 0; m < EXT2_MOUNTS; m++)
        if (mounted[m] && !mounted[m]->gone && (mounted[m]->dqn || mounted[m]->dlen))
            discard_commit(mounted[m]);
}

int ext2_readonly(struct ext2_fs *fs)
{
    return fs->readonly;
}

/* mount -o remount,rw / remount,ro (the filesystem, not one mount): made
   writable unless it may not be (a journal to replay, features, a
   read-only disk: EROFS, said); made read-only once nothing is open on it
   for writing (EBUSY), its writes out first and it marked clean. The
   caller has synced. */
int ext2_set_rw(struct ext2_fs *fs, int rw)
{
    if (fs->gone)
        return -EINVAL;
    if (rw == !fs->readonly)
        return 0;
    if (rw) {
        if (fs->ro_why) {
            kprintf("%s on %s: stays read-only (%s)\n", fs->kind, fs->bdev->name, fs->ro_why);
            return -EROFS;
        }
        struct buf *b = fsread(fs, fs->sb_block);      /* (e2fsck may have run meanwhile: its state now) */
        if (!b)
            return -EIO;
        uint16_t st = ld16(*(dle16 *)sb_field(fs, b, 58));
        brelse(b);
        fs->mount_state = st;
        fs->was_unclean = !(st & 1) || (st & 2);
        fs->readonly = 0;
        unclean_said(fs);
        sb_state(fs, 0);
        int r = bsync_dev(fs->bdev);
        return r < 0 ? r : 0;
    }
    for (uint32_t i = 0; i < fs->icap; i++)
        if (fs->icache[i] && fs->icache[i]->writers)
            return -EBUSY;
    discard_commit(fs);
    int r = bsync_dev(fs->bdev);
    if (r < 0)
        return r;
    sb_state(fs, 1);                    /* (as an unmount leaves it) */
    r = bsync_dev(fs->bdev);
    fs->readonly = 1;
    return r < 0 ? r : 0;
}

struct blkdev *ext2_bdev(struct ext2_fs *fs)
{
    return fs->bdev;
}

/* busy: a file open on it, or a process's directory (unless force) */
int ext2_umount(struct ext2_fs *fs, int force)
{
    if (fs->gone)
        return -EINVAL;
    if (!force) {
        for (uint32_t i = 0; i < fs->icap; i++)
            if (fs->icache[i] && fs->icache[i]->opens)
                return -EBUSY;
        for (int i = 0; i < proc_hi; i++)
            if (procs[i].state != P_UNUSED && ((procs[i].cwd.ip && procs[i].cwd.ip->sb == fs) ||
                                               (procs[i].root.ip && procs[i].root.ip->sb == fs)))
                return -EBUSY;
    }
    discard_commit(fs);
    sb_state(fs, 1);
    int r = bsync_dev(fs->bdev);
    if (r < 0) {                        /* (unmounted all the same, as Linux: a half-gone mount would hold its
                                           disk for ever, 0176; what was lost is said) */
        kprintf("rainyday: ext2 on %s: writes failed at unmount (%d): data may be lost\n", fs->bdev->name, r);
        r = 0;
    }
    for (uint32_t i = 0; i < fs->icap; i++)
        if (fs->icache[i])
            cache_drop(fs->icache[i], 0);
    fs->gone = 1;                       /* its inodes stay allocated: files may point at them */
    fs->readonly = 1;                   /* (and change nothing more) */
    return r;
}

int ext2_statfs(struct ext2_fs *fs, uint64_t *bsize, uint64_t *blocks, uint64_t *bfree, uint64_t *files,
                uint64_t *ffree)
{
    if (fs->gone)
        return -EINVAL;
    struct buf *b = fsread(fs, fs->sb_block);
    if (!b)
        return -EIO;
    *bsize = fs->bsize;
    *blocks = fs->blocks_count;
    *bfree = ld32(*(dle32 *)sb_field(fs, b, 12));
    *files = fs->inodes_count;
    *ffree = ld32(*(dle32 *)sb_field(fs, b, 16));
    brelse(b);
    return 0;
}

struct inode *ext2_root(struct ext2_fs *fs)
{
    return fs->root;
}

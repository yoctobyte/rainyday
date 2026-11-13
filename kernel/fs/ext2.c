/* Gibux: ext2, ext3 and ext4, read and write. Blocks come through the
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
   read-only. One filesystem at a time, on the one block device. */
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

/* the first 32 bytes of a group descriptor; ext4's 64-byte ones add the
   high halves (zero below 2^32 blocks) and the bitmap checksums' */
struct ext2_gd {
    uint32_t block_bitmap, inode_bitmap, inode_table;
    uint16_t free_blocks, free_inodes, used_dirs, flags;
    uint32_t exclude_bitmap;
    uint16_t block_csum, inode_csum, itable_unused, checksum;
};
_Static_assert(sizeof(struct ext2_gd) == 32, "ext2 group descriptor");

/* extent trees: a header, then leaves (extents) or index entries */
struct ext_hdr {
    uint16_t magic, entries, max, depth;
    uint32_t generation;
};
struct ext_leaf {
    uint32_t block;                     /* first file block */
    uint16_t len;                       /* > 32768: preallocated, reads as zeros */
    uint16_t start_hi;
    uint32_t start_lo;
};
struct ext_idx {
    uint32_t block;                     /* first file block below it */
    uint32_t leaf_lo;
    uint16_t leaf_hi, unused;
};
_Static_assert(sizeof(struct ext_hdr) == 12 && sizeof(struct ext_leaf) == 12 &&
               sizeof(struct ext_idx) == 12, "ext4 extents");
#define EXT_MAGIC 0xF30A
#define EXT_INIT_MAX 32768              /* longest initialised extent */
#define EXT_MAX_DEPTH 5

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
    uint32_t gdt_block, desc_size, reserved_gdt;
    int has_filetype, readonly;
    int extents, csum, gdt_csum, sparse, huge_file;
    uint32_t seed;                      /* metadata_csum: crc32c of the uuid (or stored) */
    uint8_t uuid[16];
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
static const char *fs_kind = "ext2";    /* ext2, ext3 or ext4, by its features */
static struct fs_ops ext2_ops;

/* ---- checksums ---- */

/* crc32c (Castagnoli), without the final inversion: ext4 chains it */
static uint32_t crc32c_table[256];

static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        crc32c_table[i] = c;
    }
}

static uint32_t crc32c(uint32_t crc, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n--)
        crc = crc32c_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return crc;
}

static uint32_t crc32c_u32(uint32_t crc, uint32_t v)
{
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

static uint8_t *sb_field(struct buf *b, uint32_t off)
{
    return b->data + fs->sb_off + off;
}

/* the superblock changed: its checksum, then dirty */
static void sb_dirty(struct buf *b)
{
    if (fs->csum)
        *(uint32_t *)sb_field(b, 0x3FC) = crc32c(0xFFFFFFFFu, sb_field(b, 0), 0x3FC);
    bdirty(b);
}

/* adjust the free counts kept in the superblock */
static void sb_add(int dblocks, int dinodes)
{
    struct buf *b = bread(fs->sb_block);
    if (!b)
        return;
    *(uint32_t *)sb_field(b, 12) += (uint32_t)dblocks;
    *(uint32_t *)sb_field(b, 16) += (uint32_t)dinodes;
    sb_dirty(b);
    brelse(b);
}

static struct buf *gd_get(uint32_t g, struct ext2_gd **gd)
{
    uint32_t per = fs->bsize / fs->desc_size;
    struct buf *b = bread(fs->gdt_block + g / per);
    if (b)
        *gd = (struct ext2_gd *)(b->data + (g % per) * fs->desc_size);
    return b;
}

/* a group descriptor changed: its checksum, then dirty its block */
static void gd_dirty(struct buf *gb, uint32_t g, struct ext2_gd *gd)
{
    uint8_t *d = (uint8_t *)gd;
    if (fs->csum) {
        uint32_t c = crc32c_u32(fs->seed, g);
        c = crc32c(c, d, 0x1E);
        c = crc32c(c, "\0", 2);
        if (fs->desc_size > 0x20)
            c = crc32c(c, d + 0x20, fs->desc_size - 0x20);
        gd->checksum = (uint16_t)c;
    } else if (fs->gdt_csum) {
        uint16_t c = crc16(0xFFFF, fs->uuid, 16);
        c = crc16(c, &g, 4);
        c = crc16(c, d, 0x1E);
        if (fs->desc_size > 0x20)
            c = crc16(c, d + 0x20, fs->desc_size - 0x20);
        gd->checksum = c;
    }
    bdirty(gb);
}

/* a bitmap changed: its checksum goes in the group descriptor */
static void bitmap_csum(struct ext2_gd *gd, struct buf *bm, int inodes)
{
    if (!fs->csum)
        return;
    uint32_t c = crc32c(fs->seed, bm->data, (inodes ? fs->ipg : fs->bpg) / 8);
    uint8_t *d = (uint8_t *)gd;
    if (inodes) {
        gd->inode_csum = (uint16_t)c;
        if (fs->desc_size >= 0x3C)
            *(uint16_t *)(d + 0x3A) = (uint16_t)(c >> 16);
    } else {
        gd->block_csum = (uint16_t)c;
        if (fs->desc_size >= 0x3A)
            *(uint16_t *)(d + 0x38) = (uint16_t)(c >> 16);
    }
}

/* does group g hold a copy of the superblock and descriptors? */
static int has_super(uint32_t g)
{
    if (!fs->sparse || g <= 1)
        return 1;
    for (uint32_t base = 3; base <= 7; base += 2) {
        uint32_t p = base;
        while (p < g)
            p *= base;
        if (p == g)
            return 1;
    }
    return 0;
}

static uint32_t group_blocks(uint32_t g)
{
    if (g == fs->ngroups - 1)
        return fs->blocks_count - fs->first_data_block - g * fs->bpg;
    return fs->bpg;
}

/* a group whose block bitmap was never written (BLOCK_UNINIT): build it:
   the superblock copy and descriptors, the group's own bitmaps and inode
   table when they lie in it, and the bits past the group's end */
static struct buf *init_block_bitmap(uint32_t g, struct ext2_gd *gd)
{
    struct buf *bm = bget_zero(gd->block_bitmap);
    if (!bm)
        return 0;
    uint32_t first = fs->first_data_block + g * fs->bpg, n = group_blocks(g);
    if (has_super(g)) {
        uint32_t gdt = (fs->ngroups * fs->desc_size + fs->bsize - 1) / fs->bsize;
        for (uint32_t i = 0; i < 1 + gdt + fs->reserved_gdt; i++)
            bm->data[i / 8] |= (uint8_t)(1 << (i % 8));
    }
    uint32_t itable = (fs->ipg * fs->inode_size + fs->bsize - 1) / fs->bsize;
    uint32_t own[2] = { gd->block_bitmap, gd->inode_bitmap };
    for (int k = 0; k < 2; k++)
        if (own[k] >= first && own[k] - first < n)
            bm->data[(own[k] - first) / 8] |= (uint8_t)(1 << ((own[k] - first) % 8));
    for (uint32_t i = 0; i < itable; i++) {
        uint32_t b = gd->inode_table + i;
        if (b >= first && b - first < n)
            bm->data[(b - first) / 8] |= (uint8_t)(1 << ((b - first) % 8));
    }
    for (uint32_t bit = n; bit < fs->bsize * 8; bit++)
        bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
    gd->flags &= (uint16_t)~BG_BLOCK_UNINIT;
    return bm;
}

/* a free block, preferring goal itself, then the blocks after it in its
   group, then the other groups */
static uint32_t alloc_block(uint32_t goal)
{
    if (goal < fs->first_data_block || goal >= fs->blocks_count)
        goal = fs->first_data_block;
    uint32_t goal_group = (goal - fs->first_data_block) / fs->bpg;
    uint32_t goal_bit = (goal - fs->first_data_block) % fs->bpg;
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
        int fresh = (gd->flags & BG_BLOCK_UNINIT) != 0;
        struct buf *bm = fresh ? init_block_bitmap(g, gd) : bread(gd->block_bitmap);
        if (!bm) {
            brelse(gb);
            return 0;
        }
        uint32_t n = group_blocks(g);
        uint32_t start = i == 0 ? goal_bit : 0;     /* the goal's group: from the goal */
        for (uint32_t k = 0; k < n; k++) {
            uint32_t bit = (start + k) % n;
            if (bm->data[bit / 8] & (1 << (bit % 8)))
                continue;
            bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
            bitmap_csum(gd, bm, 0);
            bdirty(bm);
            brelse(bm);
            gd->free_blocks--;
            gd_dirty(gb, g, gd);
            brelse(gb);
            sb_add(-1, 0);
            return fs->first_data_block + g * fs->bpg + bit;
        }
        if (fresh) {                    /* keep the bitmap just built */
            bitmap_csum(gd, bm, 0);
            bdirty(bm);
            gd_dirty(gb, g, gd);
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
    if (gd->flags & BG_BLOCK_UNINIT) {  /* nothing was allocated there */
        brelse(gb);
        return;
    }
    struct buf *bm = bread(gd->block_bitmap);
    if (bm) {
        if (bm->data[bit / 8] & (1 << (bit % 8))) {
            bm->data[bit / 8] &= (uint8_t)~(1 << (bit % 8));
            bitmap_csum(gd, bm, 0);
            bdirty(bm);
            gd->free_blocks++;
            gd_dirty(gb, g, gd);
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
        struct buf *bm;
        if (gd->flags & BG_INODE_UNINIT) {  /* never used: an all-free bitmap */
            bm = bget_zero(gd->inode_bitmap);
            if (bm) {
                for (uint32_t bit = fs->ipg; bit < fs->bsize * 8; bit++)
                    bm->data[bit / 8] |= (uint8_t)(1 << (bit % 8));
                gd->flags &= (uint16_t)~BG_INODE_UNINIT;
            }
        } else {
            bm = bread(gd->inode_bitmap);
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
            bitmap_csum(gd, bm, 1);
            bdirty(bm);
            brelse(bm);
            gd->free_inodes--;
            if (dir)
                gd->used_dirs++;
            /* the inode table is in use up to here (lazily zeroed tables) */
            if ((fs->csum || fs->gdt_csum) && fs->ipg - gd->itable_unused <= bit)
                gd->itable_unused = (uint16_t)(fs->ipg - bit - 1);
            gd_dirty(gb, g, gd);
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
            bitmap_csum(gd, bm, 1);
            bdirty(bm);
            gd->free_inodes++;
            if (dir && gd->used_dirs)
                gd->used_dirs--;
            gd_dirty(gb, g, gd);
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

/* osd2 (Linux): blocks_high +0, file_acl_high +2, uid_high +4,
   gid_high +6, checksum_lo +8; past 128 bytes: extra_isize 0x80,
   checksum_hi 0x82 */
#define OSD2_BLOCKS_HI 0
#define OSD2_UID_HI    4
#define OSD2_GID_HI    6
#define OSD2_CSUM_LO   8
#define I_EXTRA_ISIZE  0x80
#define I_CSUM_HI      0x82

/* metadata_csum: the per-inode seed that inode, extent and directory
   block checksums start from */
static uint32_t inode_seed(struct inode *ip)
{
    struct ext2_info *in = info(ip);
    return crc32c_u32(crc32c_u32(fs->seed, in->ino), in->raw.generation);
}

/* the on-disk inode at d (inode_size bytes): its checksum */
static void inode_csum(uint32_t ino, uint8_t *d)
{
    if (!fs->csum)
        return;
    struct ext2_inode *r = (struct ext2_inode *)d;
    int hi = fs->inode_size > 128 && *(uint16_t *)(d + I_EXTRA_ISIZE) >= 4;
    *(uint16_t *)(r->osd2 + OSD2_CSUM_LO) = 0;
    if (hi)
        *(uint16_t *)(d + I_CSUM_HI) = 0;
    uint32_t c = crc32c_u32(crc32c_u32(fs->seed, ino), r->generation);
    c = crc32c(c, d, fs->inode_size);
    *(uint16_t *)(r->osd2 + OSD2_CSUM_LO) = (uint16_t)c;
    if (hi)
        *(uint16_t *)(d + I_CSUM_HI) = (uint16_t)(c >> 16);
}

/* struct inode's fields into the raw copy, and that to disk */
static void inode_flush(struct inode *ip)
{
    struct ext2_info *in = info(ip);
    struct ext2_inode *r = &in->raw;
    r->mode = (uint16_t)ip->mode;
    r->uid = (uint16_t)ip->uid;         /* the high halves live in osd2 (Linux) */
    r->gid = (uint16_t)ip->gid;
    *(uint16_t *)(r->osd2 + OSD2_UID_HI) = (uint16_t)(ip->uid >> 16);
    *(uint16_t *)(r->osd2 + OSD2_GID_HI) = (uint16_t)(ip->gid >> 16);
    r->links = (uint16_t)ip->nlink;
    r->size = (uint32_t)ip->size;
    if ((ip->mode & S_IFMT) == S_IFREG || fs->extents)
        r->size_high = (uint32_t)(ip->size >> 32);
    r->mtime = r->ctime = (uint32_t)ip->mtime;
    r->blocks = (uint32_t)ip->blocks;
    if (fs->huge_file)
        *(uint16_t *)(r->osd2 + OSD2_BLOCKS_HI) = (uint16_t)(ip->blocks >> 32);
    if (fs->readonly)
        return;
    uint32_t blk, off;
    if (inode_loc(in->ino, &blk, &off) < 0)
        return;
    struct buf *b = bread(blk);
    if (!b)
        return;
    memcpy(b->data + off, r, sizeof *r);
    inode_csum(in->ino, b->data + off);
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
    ip->uid = r->uid | (uint32_t)*(uint16_t *)(r->osd2 + OSD2_UID_HI) << 16;
    ip->gid = r->gid | (uint32_t)*(uint16_t *)(r->osd2 + OSD2_GID_HI) << 16;
    ip->nlink = r->links;
    ip->size = r->size;
    if ((r->mode & S_IFMT) == S_IFREG)
        ip->size |= (uint64_t)r->size_high << 32;
    ip->mtime = r->mtime;
    ip->blocks = r->blocks;
    if (fs->huge_file)
        ip->blocks |= (uint64_t)*(uint16_t *)(r->osd2 + OSD2_BLOCKS_HI) << 32;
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

/* a data block just allocated: it reads as zeros until written */
static void zero_block(uint32_t b)
{
    struct buf *z = bget_zero(b);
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
    return e->len > EXT_INIT_MAX ? e->len - EXT_INIT_MAX : e->len;
}

static uint32_t ext_node_max(void)
{
    return (fs->bsize - sizeof(struct ext_hdr)) / sizeof(struct ext_leaf);
}

/* a tree block changed: its checksum, then dirty */
static void ext_dirty(struct inode *ip, struct buf *b)
{
    if (fs->csum) {
        struct ext_hdr *h = (struct ext_hdr *)b->data;
        uint32_t at = sizeof *h + (uint32_t)h->max * sizeof(struct ext_leaf);
        if (at + 4 <= fs->bsize)
            *(uint32_t *)(b->data + at) = crc32c(inode_seed(ip), b->data, at);
    }
    bdirty(b);
}

/* in node h, the index entry covering file block n: the last whose key
   is <= n, or the first */
static int ext_pick(struct ext_hdr *h, uint32_t n)
{
    int k = 0;
    struct ext_idx *x = ext_index(h);
    for (int i = 1; i < h->entries; i++)
        if (x[i].block <= n)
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

/* walk to the leaf for n; returns the depth (the leaf's level), or -1 */
static int ext_walk(struct inode *ip, uint32_t n, struct ext_path *p)
{
    struct ext_hdr *h = ext_root(ip);
    int depth = h->depth;
    if (h->magic != EXT_MAGIC || depth > EXT_MAX_DEPTH)
        return -1;
    p[0].b = 0;
    p[0].h = h;
    for (int l = 0; l < depth; l++) {
        if (p[l].h->entries == 0) {
            ext_path_free(p, l);
            return -1;
        }
        p[l].pick = ext_pick(p[l].h, n);
        struct buf *b = bread(ext_index(p[l].h)[p[l].pick].leaf_lo);
        if (!b || ((struct ext_hdr *)b->data)->magic != EXT_MAGIC) {
            if (b)
                brelse(b);
            ext_path_free(p, l);
            return -1;
        }
        p[l + 1].b = b;
        p[l + 1].h = (struct ext_hdr *)b->data;
    }
    return depth;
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
    for (int i = 0; i < h->entries; i++)
        if (n >= e[i].block && n - e[i].block < ext_len(&e[i]))
            return &e[i];
    return 0;
}

/* a new tree block for ip, near goal, with an empty header at depth */
static struct buf *ext_new_node(struct inode *ip, uint32_t goal, int depth, uint32_t *blk)
{
    uint32_t b = alloc_block(goal);
    if (!b)
        return 0;
    struct buf *nb = bget_zero(b);
    if (!nb) {
        free_block(b);
        return 0;
    }
    struct ext_hdr *h = (struct ext_hdr *)nb->data;
    h->magic = EXT_MAGIC;
    h->max = (uint16_t)ext_node_max();
    h->depth = (uint16_t)depth;
    ip->blocks += fs->bsize / 512;
    *blk = b;
    return nb;
}

/* make room on the way to n: grow the root by a level, or split the
   lowest full node whose parent has room. 0, or -ENOSPC/-EIO. */
static int ext_make_room(struct inode *ip, uint32_t n, struct ext_path *p, int depth)
{
    uint32_t goal = fs->first_data_block + ino_group(info(ip)->ino) * fs->bpg;
    int l = depth;
    while (l > 0 && p[l - 1].h->entries >= p[l - 1].h->max)
        l--;                            /* p[l] is full, and so is its parent */
    if (l == 0) {
        /* the root is full: its entries move to a new block below it */
        struct ext_hdr *root = p[0].h;
        uint32_t blk;
        struct buf *nb = ext_new_node(ip, goal, root->depth, &blk);
        if (!nb)
            return -ENOSPC;
        struct ext_hdr *h = (struct ext_hdr *)nb->data;
        h->entries = root->entries;
        memcpy(h + 1, root + 1, (size_t)root->entries * sizeof(struct ext_leaf));
        ext_dirty(ip, nb);
        brelse(nb);
        uint32_t key = root->depth ? ext_index(root)[0].block : ext_leaves(root)[0].block;
        root->depth++;
        root->entries = 1;
        struct ext_idx *x = ext_index(root);
        memset(x, 0, sizeof *x);
        x->block = key;
        x->leaf_lo = blk;
        return 0;
    }
    /* split p[l] (full) into two; the parent p[l-1] gains an entry */
    struct ext_hdr *h = p[l].h;
    uint32_t blk;
    struct buf *nb = ext_new_node(ip, ext_index(p[l - 1].h)[p[l - 1].pick].leaf_lo, h->depth, &blk);
    if (!nb)
        return -ENOSPC;
    struct ext_hdr *nh = (struct ext_hdr *)nb->data;
    int move, appending;
    uint32_t key;
    if (h->depth == 0) {
        struct ext_leaf *e = ext_leaves(h);
        appending = n >= e[h->entries - 1].block;
        move = appending ? 0 : h->entries / 2;      /* appending: a fresh leaf for n */
        key = appending ? n : e[h->entries - move].block;
    } else {
        struct ext_idx *x = ext_index(h);
        appending = n >= x[h->entries - 1].block;
        move = appending ? 1 : h->entries / 2;
        key = x[h->entries - move].block;
    }
    memcpy(nh + 1, (struct ext_leaf *)(h + 1) + (h->entries - move),
           (size_t)move * sizeof(struct ext_leaf));
    nh->entries = (uint16_t)move;
    h->entries = (uint16_t)(h->entries - move);
    ext_dirty(ip, nb);
    brelse(nb);
    ext_node_dirty(ip, p, l);
    struct ext_hdr *ph = p[l - 1].h;
    struct ext_idx *px = ext_index(ph);
    int at = p[l - 1].pick + 1;
    memmove(&px[at + 1], &px[at], (size_t)(ph->entries - at) * sizeof *px);
    memset(&px[at], 0, sizeof *px);
    px[at].block = key;
    px[at].leaf_lo = blk;
    ph->entries++;
    ext_node_dirty(ip, p, l - 1);
    return 0;
}

/* the disk block for file block n in an extent-mapped file; with create,
   allocate it. 0: a hole (or a preallocated block), or no space. */
static uint32_t ext_bmap(struct inode *ip, uint32_t n, int create)
{
    struct ext_path p[EXT_MAX_DEPTH + 1];
    for (int tries = 0; tries < 2 * EXT_MAX_DEPTH + 4; tries++) {
        int depth = ext_walk(ip, n, p);
        if (depth < 0)
            return 0;
        struct ext_hdr *leaf = p[depth].h;
        struct ext_leaf *e = ext_in_leaf(leaf, n);
        if (e && e->len <= EXT_INIT_MAX) {
            uint32_t pb = e->start_lo + (n - e->block);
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
                zero_block(e->start_lo + i);
            e->len = (uint16_t)len;
            ext_node_dirty(ip, p, depth);
            inode_flush(ip);
            ext_path_free(p, depth);
            continue;
        }
        /* the extent before n: grow it when the next disk block is free */
        struct ext_leaf *ex = ext_leaves(leaf), *prev = 0;
        int at = 0;
        while (at < leaf->entries && ex[at].block < n)
            at++;
        if (at > 0)
            prev = &ex[at - 1];
        uint32_t goal = prev ? prev->start_lo + (n - prev->block)
                             : fs->first_data_block + ino_group(info(ip)->ino) * fs->bpg;
        if (prev && prev->len < EXT_INIT_MAX && prev->block + prev->len == n) {
            uint32_t want = prev->start_lo + prev->len;
            uint32_t got = alloc_block(want);
            if (!got) {
                ext_path_free(p, depth);
                return 0;
            }
            if (got == want) {
                zero_block(got);
                prev->len++;
                ext_node_dirty(ip, p, depth);
                ip->blocks += fs->bsize / 512;
                ext_path_free(p, depth);
                inode_flush(ip);
                return got;
            }
            free_block(got);            /* not contiguous: a new extent below */
        }
        if (leaf->entries >= leaf->max) {
            int r = ext_make_room(ip, n, p, depth);
            ext_path_free(p, depth);
            inode_flush(ip);
            if (r < 0)
                return 0;
            continue;                   /* walk again */
        }
        uint32_t pb = alloc_block(goal);
        if (!pb) {
            ext_path_free(p, depth);
            return 0;
        }
        zero_block(pb);
        memmove(&ex[at + 1], &ex[at], (size_t)(leaf->entries - at) * sizeof *ex);
        memset(&ex[at], 0, sizeof *ex);
        ex[at].block = n;
        ex[at].len = 1;
        ex[at].start_lo = pb;
        leaf->entries++;
        ext_node_dirty(ip, p, depth);
        /* a new first entry: the keys above must not exceed it */
        if (at == 0)
            for (int l = depth - 1; l >= 0; l--) {
                struct ext_idx *x = &ext_index(p[l].h)[p[l].pick];
                if (x->block <= n)
                    break;
                x->block = n;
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
    for (uint32_t i = 0; i < len; i++) {
        free_block(start + i);
        ip->blocks -= fs->bsize / 512;
    }
}

/* drop the mappings of file blocks from keep on, below node h */
static void ext_trunc(struct inode *ip, struct ext_hdr *h, uint32_t keep)
{
    int out = 0;
    if (h->depth == 0) {
        struct ext_leaf *e = ext_leaves(h);
        for (int i = 0; i < h->entries; i++) {
            uint32_t len = ext_len(&e[i]);
            if (e[i].block >= keep) {
                free_run(ip, e[i].start_lo, len);
                continue;
            }
            if (e[i].block + len > keep) {
                uint32_t left = keep - e[i].block;
                free_run(ip, e[i].start_lo + left, len - left);
                e[i].len = (uint16_t)(e[i].len > EXT_INIT_MAX ? left + EXT_INIT_MAX : left);
            }
            e[out++] = e[i];
        }
    } else {
        struct ext_idx *x = ext_index(h);
        for (int i = 0; i < h->entries; i++) {
            if (i + 1 < h->entries && x[i + 1].block <= keep) {
                x[out++] = x[i];        /* wholly kept */
                continue;
            }
            struct buf *b = bread(x[i].leaf_lo);
            if (!b) {
                x[out++] = x[i];
                continue;
            }
            struct ext_hdr *ch = (struct ext_hdr *)b->data;
            int left = 0;
            if (ch->magic == EXT_MAGIC) {
                ext_trunc(ip, ch, x[i].block >= keep ? 0 : keep);
                left = ch->entries;
                ext_dirty(ip, b);
            }
            brelse(b);
            if (left) {
                x[out++] = x[i];
            } else {
                free_block(x[i].leaf_lo);
                ip->blocks -= fs->bsize / 512;
            }
        }
    }
    h->entries = (uint16_t)out;
}

static void ext_free_from(struct inode *ip, uint32_t keep)
{
    struct ext_hdr *h = ext_root(ip);
    if (h->magic != EXT_MAGIC)
        return;
    ext_trunc(ip, h, keep);
    if (h->entries == 0 && h->depth) {
        h->depth = 0;                   /* empty: a leaf again */
        h->max = 4;
    }
    /* a root left with one child that fits in it takes the child's place */
    while (h->depth && h->entries == 1) {
        uint32_t child = ext_index(h)[0].leaf_lo;
        struct buf *b = bread(child);
        if (!b)
            break;
        struct ext_hdr *ch = (struct ext_hdr *)b->data;
        if (ch->magic != EXT_MAGIC || ch->entries > 4) {
            brelse(b);
            break;
        }
        h->depth = ch->depth;
        h->entries = ch->entries;
        memcpy(h + 1, ch + 1, (size_t)ch->entries * sizeof(struct ext_leaf));
        brelse(b);
        free_block(child);
        ip->blocks -= fs->bsize / 512;
    }
}

/* ---- the block map ---- */

/* the disk block holding block n of the file; with create, allocate it
   (and any indirect blocks on the way). 0: a hole, or no space. */
static uint32_t bmap(struct inode *ip, uint32_t n, int create)
{
    struct ext2_info *in = info(ip);
    if (in->raw.flags & EXTENTS_FL)
        return ext_bmap(ip, n, create);
    uint32_t per = fs->bsize / 4;
    uint32_t goal = fs->first_data_block + ino_group(in->ino) * fs->bpg;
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
    if (in->raw.flags & EXTENTS_FL) {
        ext_free_from(ip, keep);
        return;
    }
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

/* metadata_csum: a directory block ends in a 12-byte entry that holds
   no name, only the block's checksum */
#define DIR_TAIL 12
#define FT_CSUM  0xDE

static int dir_has_tail(struct buf *b)
{
    struct ext2_dirent *t = (struct ext2_dirent *)(b->data + fs->bsize - DIR_TAIL);
    return t->inode == 0 && t->rec_len == DIR_TAIL && t->name_len == 0 &&
           t->file_type == FT_CSUM;
}

static void dir_set_tail(struct buf *b)
{
    struct ext2_dirent *t = (struct ext2_dirent *)(b->data + fs->bsize - DIR_TAIL);
    memset(t, 0, DIR_TAIL);
    t->rec_len = DIR_TAIL;
    t->file_type = FT_CSUM;
}

/* the bytes of a block that entries use */
static uint32_t dir_space(void)
{
    return fs->csum ? fs->bsize - DIR_TAIL : fs->bsize;
}

static void dir_csum(struct inode *dir, struct buf *b)
{
    if (fs->csum && dir_has_tail(b))
        *(uint32_t *)(b->data + fs->bsize - 4) =
            crc32c(inode_seed(dir), b->data, fs->bsize - DIR_TAIL);
}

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
        uint32_t end = fs->csum && dir_has_tail(b) ? fs->bsize - DIR_TAIL : fs->bsize;
        struct ext2_dirent *prev = 0;
        int r = 0;
        for (uint32_t off = 0; off + 8 <= end;) {
            struct ext2_dirent *e = (struct ext2_dirent *)(b->data + off);
            if (e->rec_len < 8 || off + e->rec_len > end)
                break;                  /* damaged: skip the rest of the block */
            r = fn(b, e, prev, arg);
            if (r)
                break;
            prev = e;
            off += e->rec_len;
        }
        if (b->dirty)
            dir_csum(dir, b);           /* a callback changed it */
        brelse(b);
        if (r)
            return r;
    }
    return 0;
}

/* before changing a directory: a hash tree index goes (we keep only the
   linear form), and with metadata_csum every block needs its tail -- the
   tree's blocks had another checksum instead */
static void dir_prepare(struct inode *dir)
{
    struct ext2_info *in = info(dir);
    if (!(in->raw.flags & INDEX_FL))
        return;
    in->raw.flags &= ~INDEX_FL;
    if (fs->csum) {
        uint32_t nblocks = (uint32_t)(dir->size / fs->bsize);
        for (uint32_t lb = 0; lb < nblocks; lb++) {
            uint32_t pb = bmap(dir, lb, 0);
            struct buf *b = pb ? bread(pb) : 0;
            if (!b)
                continue;
            if (!dir_has_tail(b)) {
                /* shorten the block's last entry by the tail's 12 bytes */
                uint32_t off = 0;
                struct ext2_dirent *e = 0;
                while (off + 8 <= fs->bsize) {
                    e = (struct ext2_dirent *)(b->data + off);
                    if (e->rec_len < 8 || off + e->rec_len >= fs->bsize)
                        break;
                    off += e->rec_len;
                }
                if (e && off + e->rec_len == fs->bsize &&
                    e->rec_len >= DIR_TAIL + rec_need(e->name_len)) {
                    e->rec_len = (uint16_t)(e->rec_len - DIR_TAIL);
                    dir_set_tail(b);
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
    dir_prepare(dir);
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
        fill_entry((struct ext2_dirent *)b->data, &a, (uint16_t)dir_space());
        if (fs->csum)
            dir_set_tail(b);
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
    if (fs->inode_size >= 160)          /* the fields Linux keeps past 128 bytes */
        *(uint16_t *)(b->data + off + I_EXTRA_ISIZE) = 32;
    /* ext4: data through an extent tree (a fast symlink keeps its text) */
    uint32_t type = mode & S_IFMT;
    if (fs->extents && (type == S_IFREG || type == S_IFDIR || (type == S_IFLNK && link && strlen(link) >= 60))) {
        r->flags |= EXTENTS_FL;
        struct ext_hdr *h = (struct ext_hdr *)r->block;
        h->magic = EXT_MAGIC;
        h->max = 4;
    }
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
            d->rec_len = (uint16_t)(dir_space() - 12);
            d->name_len = 2;
            d->file_type = fs->has_filetype ? FT_DIR : 0;
            d->name[0] = d->name[1] = '.';
            if (fs->csum)
                dir_set_tail(db);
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
        dir_prepare(ip);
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
    sb_dirty(b);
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
    uint32_t compat = rev ? *(uint32_t *)(sb + 92) : 0;
    uint32_t incompat = rev ? *(uint32_t *)(sb + 96) : 0;
    uint32_t ro_compat = rev ? *(uint32_t *)(sb + 100) : 0;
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
    if ((incompat & INCOMPAT_64BIT) && *(uint32_t *)(sb + 0x150)) {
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
    f->inodes_count = *(uint32_t *)(sb + 0);
    f->blocks_count = *(uint32_t *)(sb + 4);
    f->first_data_block = *(uint32_t *)(sb + 20);
    f->bpg = *(uint32_t *)(sb + 32);
    f->ipg = *(uint32_t *)(sb + 40);
    f->inode_size = rev ? *(uint16_t *)(sb + 88) : 128;
    f->first_ino = rev ? *(uint32_t *)(sb + 84) : 11;
    f->has_filetype = (incompat & INCOMPAT_FILETYPE) != 0;
    f->extents = (incompat & INCOMPAT_EXTENTS) != 0;
    f->csum = (ro_compat & RO_METADATA_CSUM) != 0;
    f->gdt_csum = !f->csum && (ro_compat & RO_GDT_CSUM);
    f->sparse = (ro_compat & RO_SPARSE_SUPER) != 0;
    f->huge_file = (ro_compat & RO_HUGE_FILE) != 0;
    f->desc_size = (incompat & INCOMPAT_64BIT) ? *(uint16_t *)(sb + 0xFE) : 32;
    f->reserved_gdt = *(uint16_t *)(sb + 0xCE);
    memcpy(f->uuid, sb + 0x68, 16);
    const char *why = 0;
    if (ro_compat & ~RO_KNOWN)
        why = "features";
    else if (incompat & INCOMPAT_RECOVER)
        why = "the journal needs recovery";
    f->readonly = readonly || blk_readonly() || why;
    crc_init();
    if (f->csum)
        f->seed = (incompat & INCOMPAT_CSUM_SEED) ? *(uint32_t *)(sb + 0x270)
                                                 : crc32c(0xFFFFFFFFu, f->uuid, 16);
    const char *kind = f->extents || f->csum || f->desc_size > 32 ? "ext4"
                     : (compat & COMPAT_JOURNAL) ? "ext3" : "ext2";
    kfree(sb);
    if (f->bpg == 0 || f->ipg == 0 || f->inode_size < 128 || f->inode_size > f->bsize ||
        f->desc_size < 32 || f->desc_size > f->bsize || (f->desc_size & (f->desc_size - 1))) {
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
    if (why && !readonly)
        kprintf("%s: read-only (%s; ro_compat %#x)\n", kind, why, ro_compat);
    fs_kind = kind;
    *root = ip;
    return 0;
}

const char *ext2_kind(void)
{
    return fs_kind;
}

int ext2_readonly(void)
{
    return fs && fs->readonly;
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

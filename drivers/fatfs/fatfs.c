/* fatfs: FAT12, FAT16 and FAT32 with long names, read and written, over FUSE
   (ticket 0181): USB sticks, memory cards, and the EFI partition an installer
   must fill. Our own program, from Microsoft's published description of the
   format; one process per mount, confined as isofs is: once it has the device
   and /dev/fuse it gives up root, the filesystem and all but a few system calls.

     fatfs [-d] [-v] [-u USER | -U] [-o OPTS] DEVICE DIR
     fatfs -t DEVICE       every file read, its CRC-32 printed (writes nothing)

     -d  in the background once mounted, the caller's input and output let go
     -v  requests on stderr
     -u  the user it becomes (65534:65534)    -U  keep root (for debugging)
     DIR /dev/fd/N: requests come on that descriptor, mounted already (libfuse's
         convention; tools/fatfstest.py drives the program with it, no root needed)
     -o  ro, uid=N, gid=N, umask=N, fmask=N, dmask=N (octal; 022)

   What a request changed is on its way to the device before its answer goes
   out: file data first, then the allocation table, then the directories (the
   other way round when something is freed). fsync and umount wait for the
   device. While changed the volume is marked as in use, as Linux and Windows do.

   Choices: names compare without regard to case; times are UTC (FAT has no time
   zone); a name in capitals that fits 8.3 gets no long name, every other one
   does; owner and mode are the mount's, except that chmod a-w sets the read-only
   attribute; no links, devices or sparse files (a hole is written as zeros); a
   deleted file that is open keeps its clusters until its last close. */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/fuse.h>
#include "../lib/confine.h"

#define FUSE_INTERRUPT 36               /* (not sent by Rainyday; Linux may) */
#define FUSE_BATCH_FORGET 42

#define MAX_SLOTS 65536u                /* a directory's most entries */
#define MAX_FILE  0xFFFFFFFFu
#define NAME_LEN  255                   /* bytes of UTF-8 */
#define END       0x0FFFFFFFu           /* fat_get: the chain's last */
#define BAD       1u                    /* fat_get: not a cluster (damage, or a read failed) */

#define A_RO   0x01
#define A_VOL  0x08
#define A_DIR  0x10
#define A_ARCH 0x20
#define A_LFN  0x0F

static int dev = -1, fuse = -1, verbose, readonly;
static uint32_t bps, clus, nfat, fatsz, rootents, rootclus, nclus;     /* clus: bytes; fatsz: bytes */
static uint32_t active, copies;         /* the first table written, how many */
static int bits;                        /* 12, 16, 32 */
static uint64_t fat_at, root_at, data_at, vol_end, info_at;
static uint32_t opt_uid, opt_gid, fmask = 022, dmask = 022;
static int ioerr;                       /* a write of the device failed in this request */

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

/* ---- the device: tables and directories through a small cache, data straight ---- */

#define CHUNK  4096u
#define CHUNKS 512
static struct chunk { uint64_t no; int ok, dirty; uint8_t b[CHUNK]; } cache[CHUNKS];

static int io(int wr, void *b, size_t n, uint64_t at)
{
    char *p = b;
    while (n) {
        ssize_t k = wr ? pwrite(dev, p, n, (off_t)at) : pread(dev, p, n, (off_t)at);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0) {
            fprintf(stderr, "fatfs: %s at %llu: %s\n", wr ? "writing" : "reading", (unsigned long long)at,
                    k ? strerror(errno) : "the device ends");
            return -EIO;
        }
        p += k;
        at += (uint64_t)k;
        n -= (size_t)k;
    }
    return 0;
}

static size_t chunk_len(uint64_t no)
{
    uint64_t left = vol_end - no * CHUNK;
    return left < CHUNK ? (size_t)left : CHUNK;
}

static void chunk_out(struct chunk *c)
{
    if (c->dirty && io(1, c->b, chunk_len(c->no), c->no * CHUNK) < 0)
        ioerr = 1;
    c->dirty = 0;
}

/* the cached bytes at a device offset, good until the next call; 0: a read failed */
static uint8_t *at(uint64_t off, int dirty)
{
    uint64_t no = off / CHUNK;
    struct chunk *c = &cache[no % CHUNKS];
    if (!c->ok || c->no != no) {
        if (off >= vol_end)
            return 0;
        if (c->ok)
            chunk_out(c);
        c->ok = 0;
        if (io(0, c->b, chunk_len(no), no * CHUNK) < 0)
            return 0;
        c->no = no;
        c->ok = 1;
        c->dirty = 0;
    }
    c->dirty |= dirty;
    return c->b + off % CHUNK;
}

/* everything changed to the device; dirs_first: directories before the tables */
static int flush(int dirs_first)
{
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < CHUNKS; i++) {
            struct chunk *c = &cache[i];
            if (c->ok && c->dirty && (c->no * CHUNK < root_at) == (pass == dirs_first))
                chunk_out(c);
        }
    int e = ioerr ? -EIO : 0;
    ioerr = 0;
    return e;
}

/* file data to the device; what the cache has of it (small clusters share a
   chunk with a directory, or were one) follows */
static int data_write(const uint8_t *b, size_t n, uint64_t off)
{
    if (io(1, (void *)(uintptr_t)b, n, off) < 0)
        return -EIO;
    for (uint64_t no = off / CHUNK; no * CHUNK < off + n; no++) {
        struct chunk *c = &cache[no % CHUNKS];
        if (!c->ok || c->no != no)
            continue;
        uint64_t from = no * CHUNK > off ? no * CHUNK : off;
        uint64_t to = (no + 1) * CHUNK < off + n ? (no + 1) * CHUNK : off + n;
        memcpy(c->b + from % CHUNK, b + (from - off), (size_t)(to - from));
    }
    return 0;
}

/* ---- the allocation table ---- */

static uint32_t next_free = 2;
static int64_t nfree = -1;              /* free clusters; -1: not counted yet */
static int64_t info_free = -1, freed;   /* what FSInfo said when mounted; the change since */
static int full;                        /* a search found none, and none was freed since */

static uint64_t entry_at(uint32_t c)
{
    return bits == 32 ? 4ull * c : bits == 16 ? 2ull * c : c + c / 2;
}

/* an entry as it is; -1: unreadable */
static int64_t fat_raw(uint32_t c)
{
    uint64_t o = fat_at + (uint64_t)active * fatsz + entry_at(c);
    uint8_t *p = at(o, 0);
    if (!p)
        return -1;
    if (bits == 32)
        return le32(p);
    if (bits == 16)
        return le16(p);
    uint32_t lo = p[0];                 /* (12 bits: its two bytes may be in two chunks) */
    if (!(p = at(o + 1, 0)))
        return -1;
    lo |= (uint32_t)p[0] << 8;
    return c & 1 ? lo >> 4 : lo & 0xFFF;
}

static void fat_put(uint32_t c, uint32_t v)
{
    for (uint32_t i = active; i < active + copies; i++) {
        uint64_t o = fat_at + (uint64_t)i * fatsz + entry_at(c);
        uint8_t *p = at(o, 1);
        if (!p) {
            ioerr = 1;
            continue;
        }
        if (bits == 32)
            put32(p, v);
        else if (bits == 16)
            put16(p, v);
        else {
            p[0] = c & 1 ? (uint8_t)((p[0] & 0x0F) | (v << 4 & 0xF0)) : (uint8_t)v;
            if (!(p = at(o + 1, 1))) {
                ioerr = 1;
                continue;
            }
            p[0] = c & 1 ? (uint8_t)(v >> 4) : (uint8_t)((p[0] & 0xF0) | (v >> 8 & 0x0F));
        }
    }
}

static int is_clus(uint32_t c) { return c >= 2 && c < nclus + 2; }

/* the cluster after c: a cluster, 0 (c is free), END or BAD */
static uint32_t fat_get(uint32_t c)
{
    int64_t r = fat_raw(c);
    if (r < 0)
        return BAD;
    uint32_t v = (uint32_t)r, eoc = bits == 32 ? 0x0FFFFFF8u : bits == 16 ? 0xFFF8u : 0xFF8u;
    if (bits == 32)
        v &= 0x0FFFFFFFu;               /* (the top four bits are not ours) */
    return v == 0 || is_clus(v) ? v : v >= eoc ? END : BAD;
}

static void fat_set(uint32_t c, uint32_t v)
{
    if (bits == 32) {
        int64_t old = fat_raw(c);
        v = (v & 0x0FFFFFFFu) | (old < 0 ? 0 : (uint32_t)old & 0xF0000000u);
    } else if (v == END)
        v = bits == 16 ? 0xFFFF : 0xFFF;
    fat_put(c, v);
}

/* a free cluster, now the end of a chain (after near if that is free); 0: none */
static uint32_t alloc(uint32_t near)
{
    uint32_t c = 0;
    if (full)
        return 0;
    if (near && is_clus(near + 1) && fat_get(near + 1) == 0)
        c = near + 1;
    else
        for (uint32_t i = 0; i < nclus && !c; i++) {
            uint32_t t = 2 + (next_free - 2 + i) % nclus;
            if (fat_get(t) == 0)
                c = t;
        }
    if (!c) {
        full = 1;
        return 0;
    }
    fat_set(c, END);
    next_free = is_clus(c + 1) ? c + 1 : 2;
    if (nfree > 0)
        nfree--;
    freed--;
    return c;
}

static void free_chain(uint32_t c)
{
    while (is_clus(c)) {                /* (a loop ends where it was freed already) */
        uint32_t n = fat_get(c);
        if (n == 0)
            break;
        fat_set(c, 0);
        if (nfree >= 0)
            nfree++;
        freed++;
        full = 0;
        if (c < next_free)
            next_free = c;
        c = n;
    }
}

static int64_t count_free(void)
{
    if (nfree < 0) {
        nfree = 0;
        for (uint32_t c = 2; c < nclus + 2; c++)
            nfree += fat_get(c) == 0;
    }
    return nfree;
}

/* ---- nodes: what the kernel holds an id of ---- */

struct node {
    struct node *hnext, *parent;
    uint64_t de;                        /* where its 8.3 entry is on the device; 0: the root, or deleted */
    uint32_t id, start, size;
    uint32_t last_i, last_c;            /* the chain walked last: its last_i'th cluster is last_c */
    uint32_t mtime, opens;              /* mtime: date << 16 | time, as on the disk */
    uint16_t adate;
    uint8_t attr, gone;
};

#define HASH 4096
static struct node *hash[HASH], **nodes;
static uint32_t nnodes, cap_nodes;      /* ids 1 .. nnodes (never used twice) */
static struct node *root;

static struct node **bucket(uint64_t de) { return &hash[(de / 32) % HASH]; }

static struct node *node_new(void)
{
    if (nnodes + 1 >= cap_nodes) {
        uint32_t cap = cap_nodes ? 2 * cap_nodes : 1024;
        struct node **t = realloc(nodes, cap * sizeof *t);
        if (!t)
            return 0;
        nodes = t;
        cap_nodes = cap;
    }
    struct node *n = calloc(1, sizeof *n);
    if (n) {
        n->id = ++nnodes;
        nodes[n->id] = n;
    }
    return n;
}

static struct node *node_id(uint64_t id) { return id >= 1 && id <= nnodes ? nodes[id] : 0; }

static void node_hash(struct node *n, uint64_t de)
{
    n->de = de;
    n->hnext = *bucket(de);
    *bucket(de) = n;
}

static void node_unhash(struct node *n)
{
    for (struct node **p = bucket(n->de); *p; p = &(*p)->hnext)
        if (*p == n) {
            *p = n->hnext;
            break;
        }
    n->de = 0;
}

static struct node *node_of(struct node *parent, uint64_t de, const uint8_t *raw)
{
    for (struct node *n = *bucket(de); n; n = n->hnext)
        if (n->de == de)
            return n;
    struct node *n = node_new();
    if (!n)
        return 0;
    n->parent = parent;
    n->attr = raw[11];
    n->start = le16(raw + 26) | (bits == 32 ? le16(raw + 20) << 16 : 0);
    n->size = n->attr & A_DIR ? 0 : le32(raw + 28);
    n->mtime = le16(raw + 24) << 16 | le16(raw + 22);
    n->adate = (uint16_t)le16(raw + 18);
    node_hash(n, de);
    return n;
}

/* the node's fields into its entry's 32 bytes */
static void node_put(const struct node *n, uint8_t *raw)
{
    raw[11] = n->attr;
    put16(raw + 18, n->adate);
    if (bits == 32)
        put16(raw + 20, n->start >> 16);
    put16(raw + 22, n->mtime);
    put16(raw + 24, n->mtime >> 16);
    put16(raw + 26, n->start);
    put32(raw + 28, n->attr & A_DIR ? 0 : n->size);
}

static void node_save(const struct node *n)
{
    if (!n->de)
        return;                         /* the root, or deleted while open */
    uint8_t *p = at(n->de, 1);
    if (p)
        node_put(n, p);
    else
        ioerr = 1;
}

/* ---- times ---- */

static uint32_t dos_time(int64_t t)     /* date << 16 | time */
{
    if (t < 315532800)
        t = 315532800;                  /* 1980 .. 2107 is what there is */
    if (t > 4354819198)
        t = 4354819198;
    int64_t days = t / 86400 + 719468;
    uint32_t s = (uint32_t)(t % 86400);
    int64_t era = days / 146097;
    uint32_t doe = (uint32_t)(days - era * 146097);
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint32_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    uint32_t y = (uint32_t)(yoe + era * 400) + (m <= 2);
    return ((y - 1980) << 9 | m << 5 | d) << 16 | (s / 3600) << 11 | (s / 60 % 60) << 5 | s % 60 / 2;
}

static int64_t unix_time(uint32_t v)
{
    uint32_t dt = v >> 16, tm = v & 0xFFFF;
    int64_t y = 1980 + (dt >> 9), m = dt >> 5 & 15, d = dt & 31;
    if (m < 1 || m > 12 || d < 1)
        return 315532800;               /* (none given) */
    y -= m <= 2;
    int64_t era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return (era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468) * 86400 +
           (tm >> 11) * 3600 + (tm >> 5 & 63) * 60 + (tm & 31) * 2;
}

static void touch(struct node *n)
{
    n->mtime = dos_time(time(0));
    n->adate = (uint16_t)(n->mtime >> 16);
}

/* ---- a node's clusters ---- */

static uint64_t clus_at(uint32_t c) { return data_at + (uint64_t)(c - 2) * clus; }
static uint32_t clusters(uint64_t size) { return (uint32_t)((size + clus - 1) / clus); }

/* its i'th cluster; 0: the chain is shorter, or damaged */
static uint32_t bmap(struct node *n, uint32_t i)
{
    uint32_t k = 0, c = n->start;
    if (n->last_c && n->last_i <= i) {
        k = n->last_i;
        c = n->last_c;
    }
    if (!is_clus(c))
        return 0;
    for (; k < i; k++) {
        c = fat_get(c);
        if (!is_clus(c))
            return 0;
    }
    n->last_i = i;
    n->last_c = c;
    return c;
}

/* its chain cut to its first keep clusters */
static int cut(struct node *n, uint32_t keep)
{
    uint32_t rest;
    if (keep) {
        uint32_t c = bmap(n, keep - 1);
        if (!c)
            return -EIO;
        rest = fat_get(c);
        if (rest != END)
            fat_set(c, END);
    } else {
        rest = n->start;
        n->start = 0;
    }
    n->last_c = 0;
    free_chain(rest);
    return 0;
}

/* its chain, of have clusters in use, made need long */
static int grow(struct node *n, uint32_t have, uint32_t need)
{
    uint32_t prev = 0;
    if (have && !(prev = bmap(n, have - 1)))
        return -EIO;
    for (uint32_t i = have; i < need; i++) {
        uint32_t c = prev ? fat_get(prev) : n->start;
        if (!is_clus(c)) {              /* (else one it had beyond its size) */
            c = alloc(prev);
            if (!c) {
                cut(n, have);
                return -ENOSPC;
            }
            if (prev)
                fat_set(prev, c);
            else
                n->start = c;
        }
        prev = c;
        n->last_i = i;
        n->last_c = c;
    }
    return 0;
}

/* len bytes at off, within its clusters: as few device calls as its runs allow */
static int move(struct node *n, int wr, uint8_t *b, uint64_t off, size_t len)
{
    while (len) {
        uint32_t i = (uint32_t)(off / clus), in = (uint32_t)(off % clus), c = bmap(n, i);
        if (!c)
            return -EIO;
        size_t k = clus - in;
        for (uint32_t e = c; k < len && fat_get(e) == e + 1; e++)
            k += clus;
        if (k > len)
            k = len;
        int e = wr ? data_write(b, k, clus_at(c) + in) : io(0, b, k, clus_at(c) + in);
        if (e < 0)
            return e;
        b += k;
        off += k;
        len -= k;
    }
    return 0;
}

static int zero(struct node *n, uint64_t from, uint64_t to)
{
    static uint8_t z[64u << 10];
    int e = 0;
    while (!e && from < to) {
        size_t k = to - from < sizeof z ? (size_t)(to - from) : sizeof z;
        e = move(n, 1, z, from, k);
        from += k;
    }
    return e;
}

/* a file's size changed, what is new zeros */
static int resize(struct node *n, uint64_t size)
{
    if (size > MAX_FILE)
        return -EFBIG;
    uint32_t have = clusters(n->size), need = clusters(size);
    int e = 0;
    if (size > n->size) {
        if (nfree >= 0 && need - have > nfree)
            return -ENOSPC;
        e = grow(n, have, need);
        if (!e && (e = zero(n, n->size, size)) < 0)
            cut(n, have);
    } else
        e = cut(n, need);
    if (e < 0)
        return e;
    n->size = (uint32_t)size;
    return 0;
}

static long file_write(struct node *n, uint64_t off, const char *b, size_t len)
{
    if (!len)
        return 0;
    if (off >= MAX_FILE)
        return -EFBIG;
    if (off + len > MAX_FILE)
        len = (size_t)(MAX_FILE - off);
    int e = off > n->size ? resize(n, off) : 0;
    if (e < 0)
        return e;
    uint32_t have = clusters(n->size), need = clusters(off + len);
    if (need > have && (e = grow(n, have, need)) < 0)
        return e;
    if ((e = move(n, 1, (uint8_t *)(uintptr_t)b, off, len)) < 0) {
        if (need > have)
            cut(n, have);
        return e;
    }
    if (off + len > n->size)
        n->size = (uint32_t)(off + len);
    return (long)len;
}

/* ---- names ---- */

/* the 8.3 entries' bytes from 0x80 on: code page 437, as Linux takes them */
static const uint16_t cp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC,
    0x00C4, 0x00C5, 0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2,
    0x00A3, 0x00A5, 0x20A7, 0x0192, 0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310,
    0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB, 0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510, 0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C,
    0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559,
    0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580, 0x03B1, 0x00DF,
    0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2,
    0x25A0, 0x00A0,
};

/* lower case, of the letters that have one in the common alphabets */
static uint16_t fold(uint16_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) ||
        (c >= 0x410 && c <= 0x42F))
        return c + 32;
    if (c >= 0x400 && c <= 0x40F)
        return c + 80;
    if ((c >= 0x100 && c <= 0x137 && c != 0x130 && c != 0x131) || (c >= 0x14A && c <= 0x177) ||
        (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x4D0 && c <= 0x52F) ||
        (c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF))
        return c | 1;
    if (((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) && (c & 1))
        return c + 1;
    return c == 0x178 ? 0xFF : c;
}

static int utf8(char *o, uint32_t c)
{
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    int n = c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    for (int i = n - 1; i > 0; i--, c >>= 6)
        o[i] = (char)(0x80 | (c & 0x3F));
    o[0] = (char)((n == 2 ? 0xC0 : n == 3 ? 0xE0 : 0xF0) | c);
    return n;
}

/* UTF-16 as UTF-8, at most NAME_LEN bytes; 0: longer, or not a name a program could use */
static int to_utf8(const uint16_t *w, int n, char *o)
{
    int l = 0;
    for (int i = 0; i < n; i++) {
        uint32_t c = w[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (w[++i] - 0xDC00u);
        else if (c >= 0xD800 && c < 0xE000)
            return 0;
        if (c < 0x20 || c == '/' || l + 4 > NAME_LEN + 1)
            return 0;
        l += utf8(o + l, c);
    }
    if (l > NAME_LEN || (l == 1 && o[0] == '.') || (l == 2 && o[0] == '.' && o[1] == '.'))
        return 0;
    o[l] = 0;
    return l;
}

/* a name asked for as UTF-16, its trailing dots gone (as Windows and Linux
   have it); its length, or -1: not UTF-8, or too long */
static int from_utf8(const char *s, uint16_t *w)
{
    const uint8_t *p = (const uint8_t *)s;
    int n = 0;
    while (*p) {
        uint32_t c = *p++;
        int more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
        if (more < 0)
            return -1;
        if (more)
            c &= 0x3Fu >> more;
        for (int i = 0; i < more; i++) {
            if ((*p & 0xC0) != 0x80)
                return -1;
            c = c << 6 | (*p++ & 0x3F);
        }
        if ((more == 2 && c < 0x800) || (more == 3 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c < 0xE000))
            return -1;
        if (n + 2 > 255 + 1)
            return -1;
        if (c >= 0x10000) {
            w[n++] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10));
            w[n++] = (uint16_t)(0xDC00 + (c & 0x3FF));
        } else
            w[n++] = (uint16_t)c;
    }
    while (n && w[n - 1] == '.')
        n--;
    return n;
}

static uint8_t checksum(const uint8_t *sn)
{
    uint8_t s = 0;
    for (int i = 0; i < 11; i++)
        s = (uint8_t)((s >> 1 | s << 7) + sn[i]);
    return s;
}

static const uint8_t lfn_pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

/* ---- directories ---- */

struct ent {
    uint32_t first, slot;               /* its entries: first .. slot, the last its 8.3 one */
    uint64_t de;
    uint8_t raw[32];
    uint16_t lw[260], sw[13];           /* the long name (lwn 0: none) and the short one */
    int lwn, swn;
};

/* where a directory's i'th entry is; 0: beyond its end */
static uint64_t slot_at(struct node *d, uint32_t i)
{
    if (i >= MAX_SLOTS)
        return 0;
    if (d == root && bits != 32)
        return i < rootents ? root_at + 32ull * i : 0;
    uint32_t per = clus / 32, c = bmap(d, i / per);
    return c ? clus_at(c) + 32ull * (i % per) : 0;
}

/* the next name from *pos on: 1, 0 at the end, or an error */
static int dir_next(struct node *d, uint32_t *pos, struct ent *e)
{
    int want = 0;                       /* the long name's part to come before this one */
    uint8_t sum = 0;
    if (d != root && !is_clus(d->start))
        return d->gone ? 0 : -EIO;
    for (;; ++*pos) {
        uint64_t o = slot_at(d, *pos);
        if (!o)
            return 0;
        const uint8_t *p = at(o, 0);
        if (!p)
            return -EIO;
        if (p[0] == 0)
            return 0;
        if (p[0] == 0xE5) {
            want = 0;
            continue;
        }
        if ((p[11] & 0x3F) == A_LFN) {
            int k = p[0] & 0x3F;
            if (p[0] & 0x40) {
                want = k >= 1 && k <= 20 ? k + 1 : 0;
                e->first = *pos;
                sum = p[13];
                e->lwn = 13 * k;
            }
            if (!want || k != want - 1 || p[13] != sum || k == 0) {
                want = 0;
                continue;
            }
            want = k;
            for (int i = 0; i < 13; i++)
                e->lw[13 * (k - 1) + i] = (uint16_t)le16(p + lfn_pos[i]);
            continue;
        }
        if (p[11] & A_VOL || p[0] == '.') {     /* the label; . and .. */
            want = 0;
            continue;
        }
        memcpy(e->raw, p, 32);
        if (want != 1 || checksum(e->raw) != sum) {
            e->first = *pos;
            e->lwn = 0;
        }
        for (int i = 0; i < e->lwn; i++)
            if (e->lw[i] == 0)
                e->lwn = i;
        e->slot = *pos;
        e->de = o;
        e->swn = 0;
        for (int part = 0; part < 2; part++) {
            int from = part ? 8 : 0, to = part ? 11 : 8, low = p[12] & (part ? 0x10 : 0x08);
            while (to > from && p[to - 1] == ' ')
                to--;
            if (part && to > from)
                e->sw[e->swn++] = '.';
            for (int i = from; i < to; i++) {
                uint8_t c = i == 0 && p[0] == 5 ? 0xE5 : p[i];
                uint16_t w = c < 0x80 ? c : cp437[c - 0x80];
                e->sw[e->swn++] = low ? fold(w) : w;
            }
        }
        ++*pos;
        return 1;
    }
}

/* the name to show: the long one, or the short one if that cannot be; 0: neither */
static int ent_name(const struct ent *e, char *o)
{
    int l = e->lwn ? to_utf8(e->lw, e->lwn, o) : 0;
    return l ? l : to_utf8(e->sw, e->swn, o);
}

static int same(const uint16_t *a, int an, const uint16_t *b, int bn)
{
    if (an != bn)
        return 0;
    for (int i = 0; i < an; i++)
        if (fold(a[i]) != fold(b[i]))
            return 0;
    return 1;
}

static int dir_find(struct node *d, const char *name, struct ent *e)
{
    uint16_t w[260];
    uint32_t pos = 0;
    int n = from_utf8(name, w), r;
    if (!(d->attr & A_DIR))
        return -ENOTDIR;
    if (n <= 0)
        return -ENOENT;
    while ((r = dir_next(d, &pos, e)) == 1)
        if (same(w, n, e->lw, e->lwn) || same(w, n, e->sw, e->swn))
            return 0;
    return r < 0 ? r : -ENOENT;
}

static int dir_empty(struct node *d)
{
    static struct ent e;
    uint32_t pos = 0;
    int r = dir_next(d, &pos, &e);
    return r < 0 ? r : !r;
}

/* the 8.3 names a long one could have, best first: itself if it fits, NAME~1
   to ~4, then with a hash of it as Windows does; how many */
#define CANDIDATES 14
static int short_names(const uint16_t *w, int n, uint32_t seed, uint8_t c[][11], int *plain)
{
    uint8_t base[8], ext[3];
    int bn = 0, en = 0, lossy = 0, k = 0, dot = -1, first = 0;
    uint32_t h = 2166136261u ^ seed;
    *plain = 1;
    for (int i = 0; i < n; i++)
        h = (h ^ w[i]) * 16777619u;
    while (first < n && (w[first] == '.' || w[first] == ' '))
        first++;
    lossy |= first > 0;
    for (int i = first; i < n; i++)
        if (w[i] == '.')
            dot = i;
    for (int i = first; i < n; i++) {
        uint16_t x = w[i];
        if (i == dot)
            continue;
        if (x == ' ' || x == '.') {
            lossy = 1;
            continue;
        }
        if (x >= 'a' && x <= 'z') {
            x -= 32;
            *plain = 0;
        } else if (x >= 0x80 || strchr("+,;=[]", x)) {
            x = '_';
            lossy = 1;
        }
        if (dot >= 0 && i > dot) {
            if (en < 3)
                ext[en++] = (uint8_t)x;
            else
                lossy = 1;
        } else if (bn < 8)
            base[bn++] = (uint8_t)x;
        else
            lossy = 1;
    }
    if (!bn) {
        base[bn++] = '_';
        lossy = 1;
    }
    *plain &= !lossy;
    for (int i = lossy ? 1 : 0; i < CANDIDATES; i++, k++) {
        memset(c[k], ' ', 11);
        memcpy(c[k] + 8, ext, (size_t)en);
        int l = bn;
        if (i == 0) {
            memcpy(c[k], base, (size_t)bn);
            continue;
        }
        if (i <= 4) {
            l = l > 6 ? 6 : l;
            memcpy(c[k], base, (size_t)l);
        } else {
            l = l > 2 ? 2 : l;
            memcpy(c[k], base, (size_t)l);
            for (int j = 0; j < 4; j++)
                c[k][l++] = (uint8_t)"0123456789ABCDEF"[h >> (4 * j) & 15];
        }
        c[k][l] = '~';
        c[k][l + 1] = (uint8_t)('0' + (i <= 4 ? i : i - 4));
    }
    return k;
}

/* a name put into d: raw's fields from byte 11 on are its entry's. *de: where */
static int dir_add(struct node *d, const char *name, const uint8_t *raw, uint64_t *de)
{
    static struct ent e;
    uint16_t w[260];
    uint8_t c[CANDIDATES][11];
    int n = from_utf8(name, w), plain, r, nc, pick;
    if (n <= 0)
        return n < 0 && strlen(name) >= 255 ? -ENAMETOOLONG : -EINVAL;
    for (int i = 0; i < n; i++)
        if (w[i] < 0x20 || w[i] == 0x7F || (w[i] < 0x80 && strchr("\"*/:<>?\\|", w[i])))
            return -EINVAL;
    if (w[n - 1] == ' ')
        return -EINVAL;                 /* (Windows could not open it) */
    if (d->gone)
        return -ENOENT;

    for (uint32_t seed = 0; ; seed++) {
        unsigned used = 0;
        uint32_t pos = 0;
        nc = short_names(w, n, seed, c, &plain);
        while ((r = dir_next(d, &pos, &e)) == 1) {
            if (same(w, n, e.lw, e.lwn) || same(w, n, e.sw, e.swn))
                return -EEXIST;
            for (int i = 0; i < nc; i++)
                if (c[i][0] == e.raw[0] && memcmp(c[i], e.raw, 11) == 0)
                    used |= 1u << i;
        }
        if (r < 0)
            return r;
        for (pick = 0; pick < nc && used & 1u << pick; pick++)
            ;
        if (pick < nc)
            break;
        if (seed > 1000)
            return -ENOSPC;
    }
    int parts = plain && pick == 0 ? 0 : (n + 12) / 13;
    uint32_t need = (uint32_t)parts + 1, start = 0, run = 0, i, end = MAX_SLOTS;

    /* room: need free entries in a row; from the end mark on all are */
    for (i = 0; run < need; i++) {
        uint64_t o = slot_at(d, i);
        if (!o) {
            if (i >= MAX_SLOTS || (d == root && bits != 32))
                return -ENOSPC;
            uint32_t had = i / (clus / 32);
            if ((r = grow(d, had, had + 1)) < 0)
                return r;
            if ((r = zero(d, (uint64_t)had * clus, (uint64_t)(had + 1) * clus)) < 0) {
                cut(d, had);
                return r;
            }
            if (end == MAX_SLOTS)
                end = i;
            o = slot_at(d, i);
        }
        const uint8_t *p = o ? at(o, 0) : 0;
        if (!p)
            return -EIO;
        if (p[0] == 0 && i < end)
            end = i;
        if (i >= end || p[0] == 0xE5) {
            if (!run++)
                start = i;
        } else
            run = 0;
    }
    uint8_t sum = checksum(c[pick]);
    for (uint32_t k = 0; k < need; k++) {
        uint8_t b[32];
        uint64_t o = slot_at(d, start + k);
        if (k < need - 1) {
            int part = parts - (int)k;          /* parts .. 1 */
            memset(b, 0, 32);
            b[0] = (uint8_t)(part | (k == 0 ? 0x40 : 0));
            b[11] = A_LFN;
            b[13] = sum;
            for (int j = 0; j < 13; j++) {
                int x = 13 * (part - 1) + j;
                put16(b + lfn_pos[j], x < n ? w[x] : x == n ? 0 : 0xFFFF);
            }
        } else {
            memcpy(b, raw, 32);
            memcpy(b, c[pick], 11);
            b[12] = 0;                  /* (no letters shown in lower case) */
            *de = o;
        }
        uint8_t *p = o ? at(o, 1) : 0;
        if (!p)
            return -EIO;
        memcpy(p, b, 32);
    }
    if (start + need > end) {           /* the end mark: what follows may be old bytes */
        uint64_t o = slot_at(d, start + need);
        uint8_t *p = o ? at(o, 0) : 0;
        if (p && p[0] && (p = at(o, 1)))
            p[0] = 0;
    }
    if (d != root) {
        touch(d);
        node_save(d);
    }
    return 0;
}

static void dir_remove(struct node *d, const struct ent *e)
{
    for (uint32_t i = e->first; i <= e->slot; i++) {
        uint64_t o = slot_at(d, i);
        uint8_t *p = o ? at(o, 1) : 0;
        if (p)
            p[0] = 0xE5;
        else
            ioerr = 1;
    }
    if (d != root) {
        touch(d);
        node_save(d);
    }
}

/* ---- the volume ---- */

static int marked, was_clean;

/* in use (1) or cleanly closed (0): Linux's bit in the boot sector, Windows' in the table */
static void mark(int in_use)
{
    uint8_t *p = at(bits == 32 ? 0x41 : 0x25, 1);
    if (p)
        *p = (uint8_t)((*p & ~1) | in_use);
    int64_t v = bits == 12 ? -1 : fat_raw(1);
    uint32_t ok = bits == 32 ? 0x08000000u : 0x8000u;
    if (v >= 0)
        fat_put(1, in_use ? (uint32_t)v & ~ok : (uint32_t)v | ok);
}

/* before the first change */
static int changing(void)
{
    if (readonly)
        return -EROFS;
    if (!marked) {
        marked = 1;
        if (was_clean)
            mark(1);
    }
    return 0;
}

static int volume(void)
{
    uint8_t b[512];
    off_t size = lseek(dev, 0, SEEK_END);
    vol_end = size > 0 ? (uint64_t)size : 0;
    if (vol_end < 512 || io(0, b, 512, 0) < 0) {
        fprintf(stderr, "fatfs: no first sector\n");
        return -1;
    }
    bps = le16(b + 11);
    uint32_t spc = b[13], reserved = le16(b + 14), total = le16(b + 19) ? le16(b + 19) : le32(b + 32);
    nfat = b[16];
    rootents = le16(b + 17);
    int is32 = le16(b + 22) == 0;
    uint64_t fs = is32 ? le32(b + 36) : le16(b + 22);
    if (memcmp(b + 3, "EXFAT", 5) == 0 || memcmp(b + 3, "NTFS", 4) == 0 || bps < 512 || bps > 4096 || bps & (bps - 1) ||
        !spc || spc & (spc - 1) || !reserved || !nfat || nfat > 4 || (b[21] != 0xF0 && b[21] < 0xF8) || !total || !fs ||
        fs * bps > 1u << 30 || (is32 && (rootents || le16(b + 42)))) {
        fprintf(stderr, "fatfs: no FAT filesystem%s\n", memcmp(b + 3, "EXFAT", 5) == 0 ? " (exFAT)" : "");
        return -1;
    }
    clus = spc * bps;
    fatsz = (uint32_t)(fs * bps);
    fat_at = (uint64_t)reserved * bps;
    root_at = fat_at + (uint64_t)nfat * fatsz;
    data_at = root_at + (rootents * 32ull + bps - 1) / bps * bps;
    uint64_t end = (uint64_t)total * bps;
    if (end > vol_end || data_at + clus > end) {
        fprintf(stderr, "fatfs: the filesystem is larger than its device, or damaged\n");
        return -1;
    }
    vol_end = end;
    uint64_t nc = (end - data_at) / clus;
    bits = is32 ? 32 : nc < 4085 ? 12 : 16;
    uint64_t can = fatsz * 8ull / (uint32_t)bits;       /* (what the table has entries for) */
    if (nc + 2 > can)
        nc = can > 2 ? can - 2 : 0;
    if (nc > 0x0FFFFFF5)
        nc = 0x0FFFFFF5;
    nclus = (uint32_t)nc;
    active = 0;
    copies = nfat;
    if (is32 && b[40] & 0x80) {         /* one table in use, no copies */
        active = b[40] & 15;
        copies = 1;
        if (active >= nfat)
            active = 0;
    }
    rootclus = is32 ? le32(b + 44) & 0x0FFFFFFF : 0;
    if (!nclus || (is32 && !is_clus(rootclus))) {
        fprintf(stderr, "fatfs: damaged: no root directory\n");
        return -1;
    }
    was_clean = !(b[is32 ? 0x41 : 0x25] & 1);
    if (bits != 12) {
        int64_t v = fat_raw(1);
        was_clean &= v >= 0 && (v & (is32 ? 0x08000000 : 0x8000)) != 0;
    }
    uint32_t info = is32 ? le16(b + 48) : 0;
    if (info && info < reserved) {
        const uint8_t *p = at((uint64_t)info * bps, 0);
        if (p && le32(p) == 0x41615252 && le32(p + 484) == 0x61417272) {
            info_at = (uint64_t)info * bps;
            if (le32(p + 488) <= nclus)
                info_free = le32(p + 488);
            if (is_clus(le32(p + 492)))
                next_free = le32(p + 492);
        }
    }
    root = node_new();
    if (!root)
        return -1;
    root->attr = A_DIR;
    root->start = rootclus;
    return 0;
}

static int sync_dev(int dirs_first)
{
    int e = flush(dirs_first);
    if (!readonly && fsync(dev) < 0 && errno != EINVAL)
        e = -EIO;
    return e;
}

static int volume_close(void)
{
    if (!marked)
        return 0;
    for (uint32_t i = 1; i <= nnodes; i++)      /* deleted, but never closed */
        if (nodes[i] && nodes[i]->gone)
            free_chain(nodes[i]->start);
    if (info_at) {
        uint8_t *p = at(info_at, 1);
        int64_t f = nfree >= 0 ? nfree : info_free >= 0 ? info_free + freed : -1;
        if (p) {
            put32(p + 488, f < 0 || f > nclus ? 0xFFFFFFFFu : (uint32_t)f);
            put32(p + 492, next_free);
        }
    }
    int e = sync_dev(0);                /* all of it there before it is called clean */
    if (!e && was_clean) {
        mark(0);
        e = sync_dev(0);
    }
    marked = 0;
    return e;
}

/* ---- operations ---- */

/* the node of a deleted entry: its clusters go now, or with its last close */
static void node_gone(struct node *n)
{
    node_unhash(n);
    n->gone = 1;
    if (n->opens)
        return;
    free_chain(n->start);
    nodes[n->id] = 0;
    /* (children of a deleted directory: none, it was empty; but one deleted while
       open still names it as its parent, which nothing follows for a deleted one) */
    free(n);
}

static int do_make(struct node *d, const char *name, int isdir, struct node **out)
{
    struct node t;
    uint8_t raw[32];
    uint64_t de = 0;
    int e;
    memset(&t, 0, sizeof t);
    memset(raw, 0, sizeof raw);
    if (!(d->attr & A_DIR))
        return -ENOTDIR;
    static struct ent have;             /* (before a cluster is looked for: the volume may be full) */
    if ((e = dir_find(d, name, &have)) != -ENOENT)
        return e ? e : -EEXIST;
    if ((e = changing()) < 0)
        return e;
    touch(&t);
    t.attr = isdir ? A_DIR : A_ARCH;
    if (isdir) {
        if ((e = grow(&t, 0, 1)) < 0)
            return e;
        if ((e = zero(&t, 0, clus)) < 0) {
            free_chain(t.start);
            return e;
        }
    }
    node_put(&t, raw);
    put16(raw + 14, t.mtime);           /* made now */
    put16(raw + 16, t.mtime >> 16);
    if ((e = dir_add(d, name, raw, &de)) < 0) {
        free_chain(t.start);
        return e;
    }
    if (isdir)
        for (int i = 0; i < 2; i++) {
            uint8_t *p = at(clus_at(t.start) + 32ull * (unsigned)i, 1);
            if (!p)
                return -EIO;
            memcpy(p, raw, 32);
            memcpy(p, i ? "..         " : ".          ", 11);
            if (i) {
                uint32_t up = d == root ? 0 : d->start; /* (the root is 0 here, on FAT32 too) */
                put16(p + 26, up);
                put16(p + 20, bits == 32 ? up >> 16 : 0);
            }
        }
    *out = node_of(d, de, raw);
    return *out ? 0 : -ENOMEM;
}

static int do_unlink(struct node *d, const char *name, int isdir)
{
    static struct ent e;
    int r = dir_find(d, name, &e);
    if (r < 0)
        return r;
    struct node *n = node_of(d, e.de, e.raw);
    if (!n)
        return -ENOMEM;
    if (isdir && !(n->attr & A_DIR))
        return -ENOTDIR;
    if (!isdir && n->attr & A_DIR)
        return -EISDIR;
    if (isdir && (r = dir_empty(n)) <= 0)
        return r < 0 ? r : -ENOTEMPTY;
    if ((r = changing()) < 0)
        return r;
    dir_remove(d, &e);
    node_gone(n);
    return 0;
}

static int do_rename(struct node *od, const char *oname, struct node *nd, const char *nname)
{
    static struct ent o, t;
    uint64_t de;
    int r = dir_find(od, oname, &o);
    if (r < 0)
        return r;
    if (!(nd->attr & A_DIR))
        return -ENOTDIR;
    struct node *n = node_of(od, o.de, o.raw), *x = 0;
    if (!n)
        return -ENOMEM;
    int isdir = n->attr & A_DIR;
    for (struct node *p = nd; isdir && p; p = p->parent)
        if (p == n)
            return -EINVAL;             /* into itself */
    r = dir_find(nd, nname, &t);
    if (r < 0 && r != -ENOENT)
        return r;
    int exists = r == 0;
    if (exists && t.de != o.de) {
        if (!(x = node_of(nd, t.de, t.raw)))
            return -ENOMEM;
        if (isdir && !(x->attr & A_DIR))
            return -ENOTDIR;
        if (!isdir && x->attr & A_DIR)
            return -EISDIR;
        if (isdir && (r = dir_empty(x)) <= 0)
            return r < 0 ? r : -ENOTEMPTY;
    }
    if ((r = changing()) < 0)
        return r;
    uint8_t raw[32];
    memcpy(raw, o.raw, 32);
    node_put(n, raw);
    if (x) {                            /* the other one's entry becomes this one's */
        uint8_t *p = at(t.de, 1);
        if (!p)
            return -EIO;
        memcpy(p + 13, raw + 13, 19);
        p[11] = raw[11];
        de = t.de;
        node_gone(x);
        dir_remove(od, &o);
    } else if (exists) {                /* its own name, written differently */
        uint8_t first[21];
        uint32_t k = o.slot - o.first + 1;
        for (uint32_t i = 0; i < k; i++) {
            uint8_t *p = at(slot_at(od, o.first + i), 0);
            first[i] = p ? p[0] : 0xE5;
        }
        dir_remove(od, &o);
        if ((r = dir_add(nd, nname, raw, &de)) < 0) {
            for (uint32_t i = 0; i < k; i++) {
                uint8_t *p = at(slot_at(od, o.first + i), 1);
                if (p)
                    p[0] = first[i];
            }
            return r;
        }
    } else {
        if ((r = dir_add(nd, nname, raw, &de)) < 0)
            return r;
        dir_remove(od, &o);
    }
    node_unhash(n);
    node_hash(n, de);
    n->parent = nd;
    if (isdir && od != nd) {
        uint64_t s = slot_at(n, 1);
        uint8_t *p = s ? at(s, 1) : 0;
        if (p && p[0] == '.' && p[1] == '.') {
            uint32_t up = nd == root ? 0 : nd->start;
            put16(p + 26, up);
            if (bits == 32)
                put16(p + 20, up >> 16);
        }
    }
    return 0;
}

static uint32_t mode_of(const struct node *n)
{
    if (n->attr & A_DIR)
        return S_IFDIR | (0777 & ~dmask);
    return S_IFREG | ((n->attr & A_RO ? 0555 : 0777) & ~fmask);
}

static int do_setattr(struct node *n, const struct fuse_setattr_in *s)
{
    int e;
    if (readonly)
        return -EROFS;
    if ((s->valid & FATTR_UID && s->uid != opt_uid) || (s->valid & FATTR_GID && s->gid != opt_gid))
        return -EPERM;
    if (s->valid & FATTR_MODE) {        /* all of the mount's bits, or all but the w ones */
        uint32_t m = s->mode & 07777, all = n->attr & A_DIR ? 0777 & ~dmask : 0777 & ~fmask;
        if (m != all && (n->attr & A_DIR || m != (all & 0555)))
            return -EPERM;
    }
    if ((e = changing()) < 0)
        return e;
    if (s->valid & FATTR_MODE && !(n->attr & A_DIR))
        n->attr = (uint8_t)(s->mode & 0222 ? n->attr & ~A_RO : n->attr | A_RO);
    if (s->valid & FATTR_SIZE) {
        if (n->attr & A_DIR)
            return -EISDIR;
        if ((e = resize(n, s->size)) < 0)
            return e;
        touch(n);
        n->attr |= A_ARCH;
    }
    if (s->valid & FATTR_MTIME)
        n->mtime = dos_time((int64_t)s->mtime);
    if (s->valid & FATTR_ATIME)
        n->adate = (uint16_t)(dos_time((int64_t)s->atime) >> 16);
    node_save(n);
    return 0;
}

/* ---- the check: everything read (-t) ---- */

static uint32_t crc_table[256];
static int bad;

static void check_dir(struct node *d, char *path, size_t pl)
{
    static uint8_t b[128u << 10];
    struct ent *e = malloc(sizeof *e);
    uint32_t pos = 0;
    int r;
    if (!e)
        exit(1);
    while ((r = dir_next(d, &pos, e)) == 1) {
        char nm[NAME_LEN + 1];
        int l = ent_name(e, nm);
        struct node *n = node_of(d, e->de, e->raw);
        if (!l || !n || pl + (size_t)l + 2 > 65536) {
            fprintf(stderr, "fatfs: %s: a name that cannot be shown\n", path);
            bad = 1;
            continue;
        }
        snprintf(path + pl, 65536 - pl, "%s%s", pl ? "/" : "", nm);
        if (n->attr & A_DIR) {
            int loop = 0;
            for (struct node *p = d; p; p = p->parent)
                loop |= p->start == n->start;
            if (loop) {
                fprintf(stderr, "fatfs: %s: inside itself\n", path);
                bad = 1;
            } else
                check_dir(n, path, strlen(path));
        } else {
            uint32_t c = 0xFFFFFFFFu;
            uint64_t o = 0;
            while (o < n->size) {
                size_t k = n->size - o < sizeof b ? (size_t)(n->size - o) : sizeof b;
                if (move(n, 0, b, o, k) < 0) {
                    fprintf(stderr, "fatfs: %s: unreadable\n", path);
                    bad = 1;
                    break;
                }
                for (size_t i = 0; i < k; i++)
                    c = crc_table[(c ^ b[i]) & 255] ^ c >> 8;
                o += k;
            }
            printf("%08x %lu %s\n", ~c, (unsigned long)n->size, path);
        }
        path[pl] = 0;
    }
    if (r < 0) {
        fprintf(stderr, "fatfs: %s: %s\n", pl ? path : "/", strerror(-r));
        bad = 1;
    }
    free(e);
}

static int check(void)
{
    static char path[65536];
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
        crc_table[i] = c;
    }
    check_dir(root, path, 0);
    return bad;
}

/* ---- the requests ---- */

#define MOST (128u << 10)               /* bytes in one read or write */
static union { struct fuse_out_header h; char b[MOST + sizeof(struct fuse_out_header)]; } out;
#define BODY (out.b + sizeof(struct fuse_out_header))
#define KEEP 3600                       /* seconds an answer stays good: nobody else changes it */

static void reply(uint64_t unique, int error, const void *data, size_t n)
{
    if (error)
        n = 0;
    if (n && data != BODY)
        memcpy(BODY, data, n);
    out.h.len = (uint32_t)(sizeof out.h + n);
    out.h.error = error;
    out.h.unique = unique;
    if (write(fuse, &out, out.h.len) < 0 && verbose)
        fprintf(stderr, "fatfs: answering: %s\n", strerror(errno));
}

static void attr_of(struct node *n, struct fuse_attr *a)
{
    memset(a, 0, sizeof *a);
    a->ino = n->id;
    a->size = n->size;
    if (n->attr & A_DIR) {
        uint32_t k = 0;
        while (n != root && k < MAX_SLOTS && bmap(n, k))
            k++;
        a->size = n == root ? (rootents ? rootents * 32u : clus) : (uint64_t)k * clus;
    }
    a->blocks = (a->size + clus - 1) / clus * (clus / 512);
    a->mtime = a->ctime = (uint64_t)unix_time(n->mtime);
    a->atime = (uint64_t)unix_time((uint32_t)n->adate << 16);
    a->mode = mode_of(n);
    a->nlink = 1;                       /* (a directory: 1, "not counted", which find understands) */
    a->uid = opt_uid;
    a->gid = opt_gid;
    a->blksize = clus;
}

static void entry_reply(uint64_t u, int e, struct node *n)
{
    struct fuse_entry_out o;
    memset(&o, 0, sizeof o);
    if (!e) {
        o.nodeid = n->id;
        o.entry_valid = o.attr_valid = KEEP;
        attr_of(n, &o.attr);
    }
    reply(u, e, &o, sizeof o);
}

static void do_readdir(uint64_t u, struct node *d, const struct fuse_read_in *rd)
{
    static struct ent e;
    size_t len = 0, size = rd->size < MOST ? rd->size : MOST;
    uint32_t pos = (uint32_t)rd->offset;
    int r;
    while ((r = dir_next(d, &pos, &e)) == 1) {
        char nm[NAME_LEN + 1];
        int l = ent_name(&e, nm);
        struct node *n = l ? node_of(d, e.de, e.raw) : 0;
        if (!n)
            continue;
        size_t rec = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + (size_t)l);
        if (len + rec > size)
            break;
        struct fuse_dirent *fd = (struct fuse_dirent *)(BODY + len);
        memset(fd, 0, rec);
        fd->ino = n->id;
        fd->off = pos;
        fd->namelen = (uint32_t)l;
        fd->type = mode_of(n) >> 12;
        memcpy(fd->name, nm, (size_t)l);
        len += rec;
    }
    reply(u, r < 0 && !len ? r : 0, BODY, len);
}

static int serve(void)
{
    static union { struct fuse_in_header h; char b[MOST + 8192]; } in;
    static struct ent ent;
    for (;;) {
        ssize_t got = read(fuse, &in, sizeof in - 1);
        if (got == 0 || (got < 0 && (errno == ENODEV || errno == ENOTCONN)))
            return volume_close() < 0;  /* unmounted */
        if (got < 0 && errno == EINTR)
            continue;
        if (got < (ssize_t)sizeof in.h) {
            fprintf(stderr, "fatfs: reading a request: %s\n", got < 0 ? strerror(errno) : "short");
            volume_close();
            return 1;
        }
        in.b[got] = 0;
        const char *arg = in.b + sizeof in.h;
        size_t alen = (size_t)got - sizeof in.h;
        uint64_t u = in.h.unique;
        struct node *n = node_id(in.h.nodeid);
        int e = 0, fe;
        if (verbose)
            fprintf(stderr, "fatfs: request %u node %llu\n", in.h.opcode, (unsigned long long)in.h.nodeid);
        switch (in.h.opcode) {          /* those without a node */
        case FUSE_INIT: {
            struct fuse_init_out o;
            memset(&o, 0, sizeof o);
            o.major = FUSE_KERNEL_VERSION;
            o.minor = FUSE_KERNEL_MINOR_VERSION;
            o.max_readahead = MOST;
            o.max_write = MOST;
            o.max_background = 1;
            o.flags = FUSE_BIG_WRITES;
            reply(u, 0, &o, sizeof o);
            continue;
        }
        case FUSE_DESTROY:
            e = volume_close();
            reply(u, e, 0, 0);
            return e < 0;
        case FUSE_FORGET:
        case FUSE_BATCH_FORGET:
        case FUSE_INTERRUPT:
            continue;                   /* (no answer) */
        case FUSE_STATFS: {
            struct fuse_statfs_out o;
            memset(&o, 0, sizeof o);
            o.st.blocks = nclus;
            o.st.bfree = o.st.bavail = (uint64_t)count_free();
            o.st.bsize = o.st.frsize = clus;
            o.st.namelen = NAME_LEN;
            reply(u, 0, &o, sizeof o);
            continue;
        }
        default:
            break;
        }
        if (!n) {
            reply(u, -ESTALE, 0, 0);
            continue;
        }
        switch (in.h.opcode) {
        case FUSE_LOOKUP:
            if ((e = dir_find(n, arg, &ent)) == 0 && !(n = node_of(n, ent.de, ent.raw)))
                e = -ENOMEM;
            entry_reply(u, e, n);
            break;
        case FUSE_SETATTR:
            e = do_setattr(n, (const struct fuse_setattr_in *)arg);
            fe = flush(0);
            e = e ? e : fe;
            /* fall through */
        case FUSE_GETATTR: {
            struct fuse_attr_out o;
            memset(&o, 0, sizeof o);
            o.attr_valid = KEEP;
            attr_of(n, &o.attr);
            reply(u, e, &o, sizeof o);
            break;
        }
        case FUSE_OPEN:
        case FUSE_OPENDIR: {
            struct fuse_open_out o;
            memset(&o, 0, sizeof o);
            if (in.h.opcode == FUSE_OPEN && readonly && (((const struct fuse_open_in *)arg)->flags & O_ACCMODE) != O_RDONLY)
                e = -EROFS;
            else
                n->opens++;
            reply(u, e, &o, sizeof o);
            break;
        }
        case FUSE_RELEASE:
        case FUSE_RELEASEDIR:
            if (n->opens)
                n->opens--;
            if (n->gone && !n->opens) {
                free_chain(n->start);
                nodes[n->id] = 0;
                free(n);
                flush(0);
            }
            reply(u, 0, 0, 0);
            break;
        case FUSE_READ: {
            const struct fuse_read_in *rd = (const struct fuse_read_in *)arg;
            size_t k = rd->size < MOST ? rd->size : MOST;
            if (n->attr & A_DIR)
                e = -EISDIR;
            else if (rd->offset >= n->size)
                k = 0;
            else if (k > n->size - rd->offset)
                k = (size_t)(n->size - rd->offset);
            if (!e)
                e = move(n, 0, (uint8_t *)BODY, rd->offset, k);
            reply(u, e, BODY, k);
            break;
        }
        case FUSE_WRITE: {
            const struct fuse_write_in *w = (const struct fuse_write_in *)arg;
            struct fuse_write_out o;
            memset(&o, 0, sizeof o);
            if (alen < sizeof *w || w->size > alen - sizeof *w)
                e = -EINVAL;
            else if (n->attr & A_DIR)
                e = -EISDIR;
            else
                e = changing();
            if (!e) {
                long k = file_write(n, w->offset, arg + sizeof *w, w->size);
                e = k < 0 ? (int)k : 0;
                o.size = k < 0 ? 0 : (uint32_t)k;
                if (!e) {
                    touch(n);
                    n->attr |= A_ARCH;
                }
                node_save(n);           /* (its size may have grown before the write failed) */
            }
            fe = flush(0);
            reply(u, e ? e : fe, &o, sizeof o);
            break;
        }
        case FUSE_READDIR:
            do_readdir(u, n, (const struct fuse_read_in *)arg);
            break;
        case FUSE_MKNOD:
        case FUSE_MKDIR: {
            int isdir = in.h.opcode == FUSE_MKDIR;
            struct node *c = 0;
            if (!isdir && ((const struct fuse_mknod_in *)arg)->mode & S_IFMT &&
                (((const struct fuse_mknod_in *)arg)->mode & S_IFMT) != S_IFREG)
                e = -EPERM;
            else
                e = do_make(n, arg + (isdir ? sizeof(struct fuse_mkdir_in) : sizeof(struct fuse_mknod_in)), isdir, &c);
            fe = flush(0);
            entry_reply(u, e ? e : fe, c);
            break;
        }
        case FUSE_UNLINK:
        case FUSE_RMDIR:
            e = do_unlink(n, arg, in.h.opcode == FUSE_RMDIR);
            fe = flush(1);
            reply(u, e ? e : fe, 0, 0);
            break;
        case FUSE_RENAME: {
            const char *a = arg + sizeof(struct fuse_rename_in);
            struct node *to = node_id(((const struct fuse_rename_in *)arg)->newdir);
            e = to ? do_rename(n, a, to, a + strlen(a) + 1) : -ESTALE;
            fe = flush(0);
            reply(u, e ? e : fe, 0, 0);
            break;
        }
        case FUSE_FSYNC:
        case FUSE_FSYNCDIR:
            reply(u, sync_dev(0), 0, 0);
            break;
        case FUSE_FLUSH:
            reply(u, 0, 0, 0);
            break;
        case FUSE_SYMLINK:
        case FUSE_LINK:
            reply(u, -EPERM, 0, 0);     /* (as Linux's vfat answers) */
            break;
        default:
            reply(u, -ENOSYS, 0, 0);    /* xattrs, locks, ...: not here */
            break;
        }
    }
}

/* ---- starting ---- */

static const int allowed[] = {
    SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_pwrite64, SYS_fsync,
    SYS_mmap, SYS_munmap, SYS_mremap, SYS_mprotect, SYS_madvise, SYS_brk, SYS_futex, SYS_clock_gettime,
    SYS_gettimeofday, SYS_time, SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_restart_syscall,
    SYS_getpid, SYS_gettid, SYS_tgkill, SYS_fstat, SYS_newfstatat, SYS_exit, SYS_exit_group,
};

static void usage(void)
{
    fprintf(stderr, "usage: fatfs [-d] [-v] [-u USER | -U] [-o OPTS] DEVICE DIR\n"
                    "       fatfs -t DEVICE     (every file read and its CRC-32)\n");
    exit(2);
}

static void options(const char *p)
{
    while (*p) {
        size_t l = strcspn(p, ",");
        if (l == 2 && strncmp(p, "ro", 2) == 0)
            readonly = 1;
        else if (strncmp(p, "uid=", 4) == 0)
            opt_uid = (uint32_t)strtoul(p + 4, 0, 10);
        else if (strncmp(p, "gid=", 4) == 0)
            opt_gid = (uint32_t)strtoul(p + 4, 0, 10);
        else if (strncmp(p, "umask=", 6) == 0)
            fmask = dmask = (uint32_t)strtoul(p + 6, 0, 8) & 0777;
        else if (strncmp(p, "fmask=", 6) == 0)
            fmask = (uint32_t)strtoul(p + 6, 0, 8) & 0777;
        else if (strncmp(p, "dmask=", 6) == 0)
            dmask = (uint32_t)strtoul(p + 6, 0, 8) & 0777;
        p += l;                         /* (others change nothing: codepage=, iocharset=, ...) */
        p += *p == ',';
    }
}

int main(int argc, char **argv)
{
    const char *user = "65534:65534";
    int ch, background = 0, testing = 0, ready = -1;
    while ((ch = getopt(argc, argv, "dvu:Uo:t")) != -1)
        switch (ch) {
        case 'd': background = 1; break;
        case 'v': verbose = 1; break;
        case 'u': user = optarg; break;
        case 'U': user = 0; break;
        case 'o': options(optarg); break;
        case 't': testing = 1; readonly = 1; break;
        default: usage();
        }
    if (argc - optind != (testing ? 1 : 2))
        usage();
    const char *src = argv[optind], *dir = argv[optind + 1];

    /* (O_EXCL on a block device: not while it is mounted, where the kernel knows it) */
    struct stat st;
    int excl = !testing && stat(src, &st) == 0 && S_ISBLK(st.st_mode) ? O_EXCL : 0;
    if (!readonly) {
        dev = open(src, O_RDWR | O_CLOEXEC | excl);
        if (dev < 0 && (errno == EROFS || errno == EACCES)) {
            fprintf(stderr, "fatfs: %s: write-protected, mounted read-only\n", src);
            readonly = 1;
        }
    }
    if (readonly)
        dev = open(src, O_RDONLY | O_CLOEXEC | excl);
    if (dev < 0) {
        fprintf(stderr, "fatfs: %s: %s\n", src, strerror(errno));
        return 1;
    }
    if (volume() < 0)
        return 1;
    if (testing)
        return check();
    if (!was_clean && !readonly)
        fprintf(stderr, "fatfs: %s was not unmounted cleanly: fsck.fat should look at it\n", src);

    if (background) {
        int p[2];
        if (pipe(p) < 0)
            return 1;
        pid_t c = fork();
        if (c < 0)
            return 1;
        if (c > 0) {                    /* the caller: the child's word (mounted) or its end */
            close(p[1]);
            char b;
            return read(p[0], &b, 1) == 1 ? 0 : 1;
        }
        close(p[0]);
        ready = p[1];
        setsid();
    }
    if (strncmp(dir, "/dev/fd/", 8) == 0) {
        fuse = atoi(dir + 8);
        return serve();
    }
    fuse = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    if (fuse < 0) {
        fprintf(stderr, "fatfs: /dev/fuse: %s\n", strerror(errno));
        return 1;
    }
    char mo[160];
    snprintf(mo, sizeof mo, "fd=%d,rootmode=40000,user_id=0,group_id=0,allow_other,default_permissions", fuse);
    if (mount(src, dir, "fuse.fatfs", (readonly ? MS_RDONLY : 0) | MS_NOSUID | MS_NODEV, mo) < 0) {
        fprintf(stderr, "fatfs: mounting on %s: %s\n", dir, strerror(errno));
        return 1;
    }
    if (ready >= 0 && !verbose) {       /* the caller's input and output let go ($(fatfs -d ...) would
                                           wait for them); what is said from here on: the kernel's log */
        int nul = open("/dev/null", O_RDWR), log = open("/dev/kmsg", O_WRONLY);
        if (nul >= 0) {
            dup2(nul, 0);
            dup2(nul, 1);
            dup2(log >= 0 ? log : nul, 2);
        }
        if (nul > 2)
            close(nul);
        if (log > 2)
            close(log);
    }
    if (user && confine_become("fatfs", user, allowed, (int)(sizeof allowed / sizeof allowed[0])) < 0) {
        fprintf(stderr, "fatfs: giving up root: %s\n", strerror(errno));
        umount2(dir, MNT_DETACH);
        return 1;
    }
    if (verbose)
        fprintf(stderr, "fatfs: %s (FAT%d, %u clusters of %u bytes) on %s\n", src, bits, nclus, clus, dir);
    if (ready >= 0) {
        if (write(ready, "m", 1) != 1)
            return 1;
        close(ready);
    }
    return serve();
}

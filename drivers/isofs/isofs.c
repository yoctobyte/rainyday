/* isofs: an ISO 9660 disc or image, read-only, served over FUSE (ticket 0173).

   isofs [-d] [-v] [-u USER | -U] [-w SECONDS] [-o OPTS] SOURCE DIR
   isofs -t [-o OPTS] SOURCE      every file read, "CRC32 SIZE PATH" for each
   isofs -L SOURCE                the disc's label

   The install disc's reader: small, no library but the C one, built by pxx
   (rumpfs has NetBSD's, with FAT and UDF beside it, and needs a rump build).
   A disc is someone else's data, so the kernel never parses it (0126): this
   process does, holding the device and /dev/fuse and nothing else, as its
   own user, under a seccomp filter (lib/confine).

   SOURCE: a device, an image file, or LABEL=NAME: the first disk with that
   volume label, optical drives (sr*) before the others. -w: wait that long
   for it (a USB stick takes a while to appear). DIR: where to mount. -u: the
   user to become (default 65534:65534); -U: stay root (tests). -d: in the
   background once mounted; else in the foreground until unmounted. -v: each
   request on stderr. -o: norock, nojoliet (Linux's names): do without those
   extensions; others are ignored.

   Names: Rock Ridge's (POSIX names, modes, owners, links) when the disc has
   it, else Joliet's (Unicode), else ISO 9660's own in lower case without the
   version. Files over 4 GB (several extents) are whole. Not here: other
   sectors than 2048 bytes, interleaved files, zisofs-compressed files
   (opening one: EOPNOTSUPP), a disc's earlier or later sessions, device
   numbers. Mounted nosuid and nodev.

   How: a nodeid is where the file's directory record is on the disc, so
   nothing is kept per file, and each request reads what it needs again
   (through a small cache). Nothing read is believed: a record ends inside
   its sector, a chain (continuation areas, extents) has a limit, a read past
   the device's end is EIO and never a short file. A damaged directory gives
   EIO, a damaged name hides its entry.

   Written from ECMA-119 (ISO 9660), SUSP 1.12, RRIP 1.12 and Microsoft's
   Joliet specification. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include "../lib/confine.h"

/* (what Rainyday's <linux/fuse.h> leaves out: the kernel does not send them) */
#ifndef FUSE_INTERRUPT
#define FUSE_INTERRUPT 36
#endif
#ifndef FUSE_BATCH_FORGET
#define FUSE_BATCH_FORGET 42
#endif

#define SECTOR    2048u
#define NAME_LEN  255
#define LINK_LEN  4095
#define MAX_DIR   (64u << 20)           /* a directory's most bytes: ~500,000 entries */
#define MAX_CE    32                    /* continuation areas of one record */
#define MAX_SECT  64                    /* extents of one file: 256 GB */

static int dev = -1, verbose;
static int rock, joliet, skip;          /* the names in use; SUSP's bytes to skip */
static int norock, nojoliet;
static uint64_t root_at;                /* the root's directory record */
static uint32_t volume_blocks;
static char label[33];

/* ---- the device, through a cache of what was read last ---- */

#define CHUNK  32768u
#define CHUNKS 64
static struct { uint64_t no; uint32_t len; uint64_t used; int ok; uint8_t *b; } cache[CHUNKS];
static uint64_t tick;

static int pread_all(void *to, size_t n, uint64_t at, size_t *got)
{
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(dev, (char *)to + done, n - done, (off_t)(at + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return -errno;
        if (r == 0)
            break;
        done += (size_t)r;
    }
    *got = done;
    return 0;
}

/* n bytes at at, all of them or an error */
static int get(void *to, uint64_t at, size_t n)
{
    uint8_t *p = to;
    while (n) {
        uint64_t no = at / CHUNK;
        uint32_t in = (uint32_t)(at % CHUNK);
        int k = -1, old = 0;
        for (int i = 0; i < CHUNKS; i++) {
            if (cache[i].ok && cache[i].no == no) {
                k = i;
                break;
            }
            if (cache[i].used < cache[old].used)
                old = i;
        }
        if (k < 0) {
            k = old;
            cache[k].ok = 0;
            if (!cache[k].b && !(cache[k].b = malloc(CHUNK)))
                return -ENOMEM;
            size_t got = 0;
            int r = pread_all(cache[k].b, CHUNK, no * CHUNK, &got);
            if (r < 0) {                /* (one bad sector must not hide its neighbours) */
                r = pread_all(p, n, at, &got);
                return r < 0 ? r : got == n ? 0 : -EIO;
            }
            cache[k].no = no;
            cache[k].len = (uint32_t)got;
            cache[k].ok = 1;
        }
        cache[k].used = ++tick;
        if (in >= cache[k].len)
            return -EIO;
        size_t m = cache[k].len - in;
        if (m > n)
            m = n;
        memcpy(p, cache[k].b + in, m);
        p += m;
        at += m;
        n -= m;
    }
    return 0;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---- dates ---- */

static int64_t date_seconds(int y, int mo, int d, int h, int mi, int s, int quarters)
{
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60 || quarters < -52 || quarters > 56)
        return 0;
    y -= mo <= 2;                       /* (years from March: the leap day last) */
    int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + h * 3600 + mi * 60 + s - (int64_t)quarters * 900;
}

static int64_t date7(const uint8_t *p)
{
    return date_seconds(1900 + p[0], p[1], p[2], p[3], p[4], p[5], (int8_t)p[6]);
}

static int digits(const uint8_t *p, int n)
{
    int v = 0;
    while (n--) {
        if (*p < '0' || *p > '9')
            return -1;
        v = v * 10 + *p++ - '0';
    }
    return v;
}

static int64_t date17(const uint8_t *p)
{
    int y = digits(p, 4), mo = digits(p + 4, 2), d = digits(p + 6, 2), h = digits(p + 8, 2);
    int mi = digits(p + 10, 2), s = digits(p + 12, 2);
    return y < 0 || h < 0 || mi < 0 || s < 0 ? 0 : date_seconds(y, mo, d, h, mi, s, (int8_t)p[16]);
}

/* ---- directory records ---- */

struct rec {
    uint64_t at;
    uint32_t len, block, size;          /* block: where the data is (behind an extended attribute record) */
    int flags, interleaved, nl;
    uint8_t b[256];
};
#define REC_DIR    0x02
#define REC_ASSOC  0x04
#define REC_MORE   0x80                 /* another extent of this file follows */

/* the record at at: 1, 0 for none there (the rest of its sector is empty), or an error */
static int rec_get(uint64_t at, struct rec *r)
{
    uint32_t room = SECTOR - (uint32_t)(at % SECTOR);
    uint8_t len;
    int e = get(&len, at, 1);
    if (e < 0)
        return e;
    if (len == 0)
        return 0;
    if (len < 34 || len > room)
        return -EIO;
    if ((e = get(r->b, at, len)) < 0)
        return e;
    r->b[0] = len;
    r->at = at;
    r->len = len;
    r->nl = r->b[32];
    if (r->nl < 1 || 33 + r->nl > (int)len)
        return -EIO;
    r->block = le32(r->b + 2) + r->b[1];
    r->size = le32(r->b + 10);
    r->flags = r->b[25];
    r->interleaved = r->b[26] | r->b[27];
    return 1;
}

/* the record behind r in its directory, wherever that is */
static int rec_after(const struct rec *r, struct rec *n)
{
    uint64_t at = r->at + r->len;
    int e = at % SECTOR ? rec_get(at, n) : 0;
    if (e == 0)
        e = rec_get((at + SECTOR - 1) / SECTOR * SECTOR, n);
    return e == 0 ? -EIO : e;
}

/* ---- Rock Ridge, in a record's system use area ---- */

struct rr {
    int has_px, has_nm, has_sl, bad, moved, zisofs;
    uint32_t mode, nlink, uid, gid, child;      /* child: CL's block, a directory moved elsewhere */
    int64_t mtime, atime, ctime;
    int nl, ll, joined;
    char name[NAME_LEN + 1], link[LINK_LEN + 1];
};

static void link_add(struct rr *x, const char *s, int n)
{
    if (x->ll + n > LINK_LEN) {
        x->bad = 1;
        return;
    }
    memcpy(x->link + x->ll, s, (size_t)n);
    x->ll += n;
}

static void rr_link(struct rr *x, const uint8_t *p, int n)
{
    x->has_sl = 1;
    while (n >= 2) {
        int fl = p[0], l = p[1];
        if (2 + l > n) {
            x->bad = 1;
            return;
        }
        if (!x->joined && x->ll && x->link[x->ll - 1] != '/')
            link_add(x, "/", 1);
        if (fl & 8) {
            x->ll = 0;
            link_add(x, "/", 1);
        } else if (fl & 4)
            link_add(x, "..", 2);
        else if (fl & 2)
            link_add(x, ".", 1);
        else
            link_add(x, (const char *)p + 2, l);
        x->joined = fl & 1;             /* (the component goes on in the next) */
        p += 2 + l;
        n -= 2 + l;
    }
}

static void rr_times(struct rr *x, const uint8_t *p, int n)
{
    int fl = p[0], size = fl & 0x80 ? 17 : 7;
    p++;
    n--;
    for (int i = 0; i < 7 && n >= size; i++) {
        if (!(fl & 1 << i))
            continue;
        int64_t t = size == 17 ? date17(p) : date7(p);
        if (i == 1)
            x->mtime = t;
        else if (i == 2)
            x->atime = t;
        else if (i == 3)
            x->ctime = t;
        p += size;
        n -= size;
    }
}

/* r's entries; from: SUSP's skip (0 for the root's own ".", which says it).
   Returns the SP entry's skip, or -1 without one */
static int rr_get(const struct rec *r, int from, struct rr *x)
{
    static uint8_t area[SECTOR];
    int sp = -1, areas = 0;
    memset(x, 0, offsetof(struct rr, name));
    x->mtime = x->atime = x->ctime = date7(r->b + 18);
    int start = 33 + r->nl + !(r->nl & 1) + from, n = (int)r->len - start;
    if (n < 4)
        return -1;
    memcpy(area, r->b + start, (size_t)n);
    for (;;) {
        uint32_t ce_block = 0, ce_at = 0, ce_len = 0;
        const uint8_t *p = area;
        while (n >= 4) {
            int l = p[2];
            if (l < 4 || l > n)
                break;
            unsigned sig = (unsigned)p[0] << 8 | p[1];
            if (sig == ('S' << 8 | 'P') && l >= 7 && p[4] == 0xBE && p[5] == 0xEF)
                sp = p[6];
            else if (sig == ('C' << 8 | 'E') && l >= 28) {
                ce_block = le32(p + 4);
                ce_at = le32(p + 12);
                ce_len = le32(p + 20);
            } else if (sig == ('S' << 8 | 'T'))
                break;
            else if (sig == ('P' << 8 | 'X') && l >= 36) {
                x->has_px = 1;
                x->mode = le32(p + 4);
                x->nlink = le32(p + 12);
                x->uid = le32(p + 20);
                x->gid = le32(p + 28);
            } else if (sig == ('N' << 8 | 'M') && l >= 5) {
                if (p[4] & 6)           /* ("." and "..": the record says it itself) */
                    ;
                else if (x->nl + l - 5 > NAME_LEN)
                    x->bad = 1;
                else {
                    memcpy(x->name + x->nl, p + 5, (size_t)(l - 5));
                    x->nl += l - 5;
                    x->has_nm = 1;
                }
            } else if (sig == ('S' << 8 | 'L') && l >= 5)
                rr_link(x, p + 5, l - 5);
            else if (sig == ('T' << 8 | 'F') && l >= 5)
                rr_times(x, p + 4, l - 4);
            else if (sig == ('C' << 8 | 'L') && l >= 12)
                x->child = le32(p + 4);
            else if (sig == ('R' << 8 | 'E'))
                x->moved = 1;
            else if (sig == ('Z' << 8 | 'F'))
                x->zisofs = 1;
            p += l;
            n -= l;
        }
        if (!ce_len)
            break;
        if (++areas > MAX_CE || ce_at >= SECTOR || ce_len > SECTOR - ce_at ||
            get(area, (uint64_t)ce_block * SECTOR + ce_at, ce_len) < 0) {
            x->bad = 1;
            break;
        }
        n = (int)ce_len;
    }
    x->name[x->nl] = 0;
    x->link[x->ll] = 0;
    return sp;
}

/* ---- names ---- */

static int utf8(char *o, uint32_t c)
{
    if (c < 0x80)
        return o[0] = (char)c, 1;
    if (c < 0x800)
        return o[0] = (char)(0xC0 | c >> 6), o[1] = (char)(0x80 | (c & 63)), 2;
    if (c < 0x10000)
        return o[0] = (char)(0xE0 | c >> 12), o[1] = (char)(0x80 | (c >> 6 & 63)), o[2] = (char)(0x80 | (c & 63)), 3;
    o[0] = (char)(0xF0 | c >> 18);
    o[1] = (char)(0x80 | (c >> 12 & 63));
    o[2] = (char)(0x80 | (c >> 6 & 63));
    o[3] = (char)(0x80 | (c & 63));
    return 4;
}

/* r's name (x: its Rock Ridge entries, read when rock): its length, 0 for
   an entry not to show */
static int name_of(const struct rec *r, const struct rr *x, char *o)
{
    const uint8_t *s = r->b + 33;
    int n = 0;
    if (r->nl == 1 && s[0] <= 1) {      /* "." and ".." */
        strcpy(o, s[0] ? ".." : ".");
        return 1 + s[0];
    }
    if (r->flags & REC_ASSOC)
        return 0;
    if (rock && (x->bad || x->moved))
        return 0;
    if (rock && x->has_nm) {
        n = x->nl;
        memcpy(o, x->name, (size_t)n);
    } else if (joliet) {
        char b[4 * 128];
        for (int i = 0; i + 1 < r->nl; i += 2) {
            uint32_t c = (uint32_t)s[i] << 8 | s[i + 1];
            if (c == ';')
                break;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < r->nl && (s[i + 2] & 0xFC) == 0xDC) {
                c = 0x10000 + ((c & 0x3FF) << 10) + (((uint32_t)s[i + 2] << 8 | s[i + 3]) & 0x3FF);
                i += 2;
            } else if (c >= 0xD800 && c < 0xE000)
                c = 0xFFFD;
            n += utf8(b + n, c);
        }
        if (n > NAME_LEN)
            return 0;
        memcpy(o, b, (size_t)n);
    } else {
        for (; n < r->nl && s[n] != ';'; n++)
            o[n] = (char)(s[n] >= 'A' && s[n] <= 'Z' ? s[n] + 32 : s[n]);
        if (n > 1 && o[n - 1] == '.')
            n--;
    }
    o[n] = 0;
    if (n == 0 || memchr(o, '/', (size_t)n) || memchr(o, 0, (size_t)n) || !strcmp(o, ".") || !strcmp(o, ".."))
        return 0;
    return n;
}

/* ---- files ---- */

struct extent { uint64_t at; uint32_t size; };

/* r's extents: how many, or an error */
static int extents(const struct rec *r, struct extent *x)
{
    struct rec a = *r, b;
    for (int n = 0; n < MAX_SECT; ) {
        if (a.interleaved)
            return -EIO;
        x[n].at = (uint64_t)a.block * SECTOR;
        x[n++].size = a.size;
        if (!(a.flags & REC_MORE))
            return n;
        int e = rec_after(&a, &b);
        if (e < 0)
            return e;
        if (b.nl != a.nl || memcmp(b.b + 33, a.b + 33, (size_t)a.nl) != 0)
            return -EIO;
        a = b;
    }
    return -EIO;
}

struct node {
    struct rec r;
    struct rr x;
    uint32_t block, mode;
    uint64_t size;
};

/* a directory's own record: its first, "." */
static int dot(uint32_t block, struct rec *r)
{
    int e = rec_get((uint64_t)block * SECTOR, r);
    if (e <= 0)
        return e < 0 ? e : -EIO;
    return r->nl == 1 && r->b[33] == 0 && r->flags & REC_DIR ? 0 : -EIO;
}

static int node_of(const struct rec *r, int is_root, struct node *n)
{
    static struct rec d;
    int e;
    n->r = *r;
    n->block = r->block;
    n->size = r->size;
    int dir = r->flags & REC_DIR;
    if (rock) {
        rr_get(r, is_root ? 0 : skip, &n->x);
        if (n->x.child || is_root) {    /* what it is, the directory itself says */
            uint32_t b = n->x.child ? n->x.child : r->block;
            if ((e = dot(b, &d)) < 0)
                return e;
            n->block = d.block;
            n->size = d.size;
            dir = 1;
            rr_get(&d, is_root ? 0 : skip, &n->x);
        }
    } else {
        memset(&n->x, 0, offsetof(struct rr, name));
        n->x.mtime = n->x.atime = n->x.ctime = date7(r->b + 18);
    }
    n->mode = 0555;
    uint32_t type = S_IFREG;
    if (n->x.has_px) {
        n->mode = n->x.mode & 07777;
        type = n->x.mode & S_IFMT;
        if (type != S_IFLNK && type != S_IFCHR && type != S_IFBLK && type != S_IFIFO && type != S_IFSOCK)
            type = S_IFREG;
    }
    if (dir)
        type = S_IFDIR;
    n->mode |= type;
    if (type == S_IFLNK) {
        if (!n->x.has_sl || n->x.bad)
            return -EIO;
        n->size = (uint64_t)n->x.ll;
    } else if (type == S_IFREG && r->flags & REC_MORE) {
        struct extent x[MAX_SECT];
        int k = extents(r, x);
        if (k < 0)
            return k;
        n->size = 0;
        for (int i = 0; i < k; i++)
            n->size += x[i].size;
    } else if (type != S_IFREG && type != S_IFDIR)
        n->size = 0;
    return 0;
}

static int node_load(uint64_t id, struct node *n)
{
    static struct rec r;
    int e = rec_get(id == FUSE_ROOT_ID ? root_at : id, &r);
    if (e <= 0)
        return e < 0 ? e : -ENOENT;
    return node_of(&r, id == FUSE_ROOT_ID, n);
}

/* up to want bytes of r's data at off: how many (fewer at the end only) */
static long file_read(const struct rec *r, uint64_t off, char *to, size_t want)
{
    struct extent x[MAX_SECT];
    int k = extents(r, x);
    if (k < 0)
        return k;
    size_t done = 0;
    for (int i = 0; i < k && done < want; i++) {
        if (off >= x[i].size) {
            off -= x[i].size;
            continue;
        }
        size_t m = x[i].size - (size_t)off, got = 0;
        if (m > want - done)
            m = want - done;
        int e = pread_all(to + done, m, x[i].at + off, &got);
        if (e < 0 || got < m)           /* (never a file cut short in silence) */
            return e < 0 ? e : -EIO;
        done += m;
        off = 0;
    }
    return (long)done;
}

/* ---- directories ---- */

struct dir { uint64_t base, size, pos; };

static int dir_open(const struct node *n, struct dir *d)
{
    if ((n->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if (n->size > MAX_DIR)
        return -EIO;
    d->base = (uint64_t)n->block * SECTOR;
    d->size = n->size;
    d->pos = 0;
    return 0;
}

/* the next file's (first) record: 1, 0 at the end, or an error; pos is then
   behind all of its records */
static int dir_next(struct dir *d, struct rec *r)
{
    static struct rec more;
    int first = 1;
    for (;;) {
        if (d->pos >= d->size)
            return first ? 0 : -EIO;
        int e = rec_get(d->base + d->pos, first ? r : &more);
        if (e < 0)
            return e;
        if (e == 0) {
            d->pos = (d->pos / SECTOR + 1) * SECTOR;
            continue;
        }
        d->pos += first ? r->len : more.len;
        if (!((first ? r : &more)->flags & REC_MORE))
            return 1;
        first = 0;
    }
}

/* name in the directory: its record. From where the last search ended
   (ls -l asks in the directory's order), then from the start */
static int dir_find(uint64_t id, struct dir *d, const char *name, struct rec *r)
{
    static uint64_t hint_id, hint_pos;
    static struct rr x;
    uint64_t from = hint_id == id && hint_pos < d->size ? hint_pos : 0;
    char nm[NAME_LEN + 1];
    size_t want = strlen(name);
    for (int pass = 0; pass < 2; pass++) {
        d->pos = pass ? 0 : from;
        while (!pass || d->pos < from) {
            int e = dir_next(d, r);
            if (e < 0)
                return e;
            if (e == 0)
                break;
            if (r->nl == 1 && r->b[33] <= 1)
                continue;
            if (rock)
                rr_get(r, skip, &x);
            if ((size_t)name_of(r, &x, nm) == want && memcmp(nm, name, want) == 0) {
                hint_id = id;
                hint_pos = d->pos;
                return 0;
            }
        }
    }
    return -ENOENT;
}

/* ---- the volume ---- */

static int volume(int say)
{
    static uint8_t v[SECTOR];
    static struct rec r;
    static struct rr x;
    uint64_t primary = 0, uni = 0;
    for (uint32_t s = 16; s < 16 + 64; s++) {
        int e = get(v, (uint64_t)s * SECTOR, SECTOR);
        if (e < 0 || memcmp(v + 1, "CD001", 5) != 0)
            break;
        if (v[0] == 255)
            break;
        if (v[0] == 1 && !primary) {
            if ((v[128] | v[129] << 8) != (int)SECTOR) {
                if (say)
                    fprintf(stderr, "isofs: blocks of %d bytes: only 2048 is served\n", v[128] | v[129] << 8);
                return -1;
            }
            primary = (uint64_t)s * SECTOR + 156;
            volume_blocks = le32(v + 80);
            memcpy(label, v + 40, 32);
            label[32] = 0;
            for (int i = 31; i >= 0 && (label[i] == ' ' || label[i] == 0); i--)
                label[i] = 0;
        } else if (v[0] == 2 && !uni && v[88] == '%' && v[89] == '/' && (v[90] == '@' || v[90] == 'C' || v[90] == 'E'))
            uni = (uint64_t)s * SECTOR + 156;
    }
    if (!primary) {
        if (say)
            fprintf(stderr, "isofs: no ISO 9660 filesystem\n");
        return -1;
    }
    root_at = primary;
    if (!norock && rec_get(primary, &r) == 1 && dot(r.block, &r) == 0) {
        int sp = rr_get(&r, 0, &x);
        if (sp >= 0 && x.has_px) {
            rock = 1;
            skip = sp;
        }
    }
    if (!rock && uni && !nojoliet) {
        joliet = 1;
        root_at = uni;
    }
    return 0;
}

static void volume_close(void)
{
    close(dev);
    dev = -1;
    for (int i = 0; i < CHUNKS; i++)
        cache[i].ok = 0;
    rock = joliet = skip = 0;
}

/* LABEL=NAME: the disk that has it, opened; its device's path */
static int find_label(const char *want, char *path, size_t cap)
{
    for (int optical = 1; optical >= 0; optical--) {
        DIR *d = opendir("/sys/class/block");
        if (!d)
            return -1;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' || (strncmp(e->d_name, "sr", 2) == 0) != optical)
                continue;
            snprintf(path, cap, "/dev/%s", e->d_name);
            if ((dev = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK)) < 0)
                continue;
            if (volume(0) == 0 && strcmp(label, want) == 0) {
                closedir(d);
                return 0;
            }
            volume_close();
        }
        closedir(d);
    }
    return -1;
}

/* ---- the check: everything read (-t) ---- */

static uint32_t crc_table[256];
static uint64_t *seen;
static size_t nseen, cap_seen;
static int bad;

static void complain(const char *path, int e)
{
    fprintf(stderr, "isofs: %s: %s\n", *path ? path : "/", strerror(-e));
    bad = 1;
}

static void check_file(const struct node *n, const char *path)
{
    static char b[128u << 10];
    uint32_t c = 0xFFFFFFFFu;
    for (uint64_t at = 0; at < n->size; ) {
        long k = file_read(&n->r, at, b, sizeof b);
        if (k <= 0) {
            complain(path, k ? (int)k : -EIO);
            return;
        }
        for (long i = 0; i < k; i++)
            c = crc_table[(c ^ (uint8_t)b[i]) & 255] ^ c >> 8;
        at += (uint64_t)k;
    }
    printf("%08x %llu %s\n", ~c, (unsigned long long)n->size, path);
}

static void check_dir(const struct node *n, char *path, int depth)
{
    struct dir d;
    int e = dir_open(n, &d);
    if (!e && depth > 200)
        e = -ELOOP;
    for (size_t i = 0; !e && i < nseen; i++)
        if (seen[i] == d.base)
            e = -ELOOP;                 /* (a directory inside itself, or twice) */
    if (!e && nseen == cap_seen) {
        cap_seen = cap_seen ? 2 * cap_seen : 256;
        seen = realloc(seen, cap_seen * sizeof *seen);
        if (!seen)
            exit(1);
    }
    if (e) {
        complain(path, e);
        return;
    }
    seen[nseen++] = d.base;
    struct rec *r = malloc(sizeof *r);
    struct node *c = malloc(sizeof *c);
    if (!r || !c)
        exit(1);
    size_t pl = strlen(path);
    while ((e = dir_next(&d, r)) == 1) {
        char nm[NAME_LEN + 1];
        if (r->nl == 1 && r->b[33] <= 1)
            continue;
        if (rock)
            rr_get(r, skip, &c->x);
        int l = name_of(r, &c->x, nm);
        if (!l) {
            if (rock && c->x.bad)
                complain(path, -EIO);
            continue;
        }
        if (pl + 2 + (size_t)l > 65536) {
            complain(path, -ENAMETOOLONG);
            continue;
        }
        sprintf(path + pl, "%s%s", pl ? "/" : "", nm);
        int ne = node_of(r, 0, c);
        if (ne < 0)
            complain(path, ne);
        else if ((c->mode & S_IFMT) == S_IFDIR)
            check_dir(c, path, depth + 1);
        else if ((c->mode & S_IFMT) == S_IFLNK)
            printf("link %s %s\n", path, c->x.link);
        else if ((c->mode & S_IFMT) == S_IFREG)
            check_file(c, path);
        path[pl] = 0;
    }
    if (e < 0)
        complain(path, e);
    free(r);
    free(c);
}

static int check(void)
{
    static char path[65536 + NAME_LEN + 4];
    static struct node n;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
        crc_table[i] = c;
    }
    int e = node_load(FUSE_ROOT_ID, &n);
    if (e < 0)
        complain("", e);
    else
        check_dir(&n, path, 0);
    return bad;
}

/* ---- the requests ---- */

static int fuse = -1;
static union { struct fuse_out_header h; char b[(128u << 10) + sizeof(struct fuse_out_header)]; } out;
#define BODY (out.b + sizeof(struct fuse_out_header))
#define ROOM (sizeof out - sizeof(struct fuse_out_header))
#define KEEP 3600                       /* seconds an answer stays good: a disc does not change */

static void reply(uint64_t unique, int error, const void *data, size_t n)
{
    if (n && data != BODY)
        memcpy(BODY, data, n);
    out.h.len = (uint32_t)(sizeof out.h + n);
    out.h.error = error;
    out.h.unique = unique;
    if (write(fuse, &out, out.h.len) < 0 && verbose)
        fprintf(stderr, "isofs: answering: %s\n", strerror(errno));
}

static void attr_of(const struct node *n, uint64_t id, struct fuse_attr *a)
{
    memset(a, 0, sizeof *a);
    a->ino = id;
    a->size = n->size;
    a->blocks = (n->size + 511) / 512;
    a->mtime = (uint64_t)n->x.mtime;
    a->atime = (uint64_t)n->x.atime;
    a->ctime = (uint64_t)n->x.ctime;
    a->mode = n->mode;
    /* (a directory: 1, "not counted", which find understands) */
    a->nlink = (n->mode & S_IFMT) != S_IFDIR && n->x.has_px && n->x.nlink ? n->x.nlink : 1;
    a->uid = n->x.has_px ? n->x.uid : 0;
    a->gid = n->x.has_px ? n->x.gid : 0;
    a->blksize = SECTOR;
}

static void do_readdir(uint64_t u, const struct node *n, const struct fuse_read_in *rd, uint64_t id)
{
    static struct rec r;
    static struct node c;
    struct dir d;
    size_t len = 0, size = rd->size < ROOM ? rd->size : ROOM;
    int e = dir_open(n, &d);
    d.pos = rd->offset;
    while (!e && (e = dir_next(&d, &r)) == 1) {
        char nm[NAME_LEN + 1];
        e = 0;
        if (rock)
            rr_get(&r, skip, &c.x);
        int l = name_of(&r, &c.x, nm);
        if (!l)
            continue;
        size_t rec = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + (size_t)l);
        if (len + rec > size)
            break;
        struct fuse_dirent *fd = (struct fuse_dirent *)(BODY + len);
        memset(fd, 0, rec);
        fd->ino = r.nl == 1 && r.b[33] <= 1 ? id : r.at;
        fd->off = d.pos;
        fd->namelen = (uint32_t)l;
        fd->type = r.nl == 1 && r.b[33] <= 1 ? DT_DIR
                 : node_of(&r, 0, &c) < 0 ? DT_UNKNOWN : (c.mode & S_IFMT) >> 12;
        memcpy(fd->name, nm, (size_t)l);
        len += rec;
    }
    if (e < 0 && !len)                  /* (what came before the damage first, then the error) */
        reply(u, e, 0, 0);
    else
        reply(u, 0, BODY, len);
}

static int serve(void)
{
    static union { struct fuse_in_header h; char b[(128u << 10) + 8192]; } in;
    static struct node n;
    static struct rec r;
    for (;;) {
        ssize_t got = read(fuse, &in, sizeof in - 1);
        if (got < 0 && (errno == ENODEV || errno == ENOTCONN))
            return 0;                   /* unmounted */
        if (got < 0 && errno == EINTR)
            continue;
        if (got < (ssize_t)sizeof in.h) {
            fprintf(stderr, "isofs: reading a request: %s\n", got < 0 ? strerror(errno) : "short");
            return 1;
        }
        in.b[got] = 0;
        const char *arg = in.b + sizeof in.h;
        uint64_t u = in.h.unique, id = in.h.nodeid;
        int e = 0;
        if (verbose)
            fprintf(stderr, "isofs: request %u node %llu\n", in.h.opcode, (unsigned long long)id);
        switch (in.h.opcode) {
        case FUSE_INIT: {
            struct fuse_init_out o;
            memset(&o, 0, sizeof o);
            o.major = FUSE_KERNEL_VERSION;
            o.minor = FUSE_KERNEL_MINOR_VERSION;
            o.max_readahead = 128u << 10;
            o.max_write = 128u << 10;
            o.max_background = 1;
            reply(u, 0, &o, sizeof o);
            break;
        }
        case FUSE_DESTROY:
            reply(u, 0, 0, 0);
            return 0;
        case FUSE_FORGET:
        case FUSE_BATCH_FORGET:
        case FUSE_INTERRUPT:
            break;                      /* (no answer) */
        case FUSE_LOOKUP: {
            struct dir d;
            if ((e = node_load(id, &n)) == 0 && (e = dir_open(&n, &d)) == 0 &&
                (e = dir_find(id, &d, arg, &r)) == 0 && (e = node_of(&r, 0, &n)) == 0) {
                struct fuse_entry_out o;
                memset(&o, 0, sizeof o);
                o.nodeid = r.at;
                o.entry_valid = o.attr_valid = KEEP;
                attr_of(&n, r.at, &o.attr);
                reply(u, 0, &o, sizeof o);
            } else
                reply(u, e, 0, 0);
            break;
        }
        case FUSE_GETATTR:
            if ((e = node_load(id, &n)) == 0) {
                struct fuse_attr_out o;
                memset(&o, 0, sizeof o);
                o.attr_valid = KEEP;
                attr_of(&n, id, &o.attr);
                reply(u, 0, &o, sizeof o);
            } else
                reply(u, e, 0, 0);
            break;
        case FUSE_READLINK:
            if ((e = node_load(id, &n)) == 0 && (n.mode & S_IFMT) != S_IFLNK)
                e = -EINVAL;
            reply(u, e, n.x.link, e ? 0 : (size_t)n.x.ll);
            break;
        case FUSE_OPEN:
        case FUSE_OPENDIR: {
            struct fuse_open_out o;
            memset(&o, 0, sizeof o);
            e = node_load(id, &n);
            if (!e && in.h.opcode == FUSE_OPEN && (((const struct fuse_open_in *)arg)->flags & O_ACCMODE) != O_RDONLY)
                e = -EROFS;
            if (!e && n.x.zisofs && in.h.opcode == FUSE_OPEN)
                e = -EOPNOTSUPP;
            reply(u, e, &o, e ? 0 : sizeof o);
            break;
        }
        case FUSE_READ: {
            const struct fuse_read_in *rd = (const struct fuse_read_in *)arg;
            e = rec_get(id, &r);
            long k = e <= 0 ? (e ? e : -EIO)
                            : file_read(&r, rd->offset, BODY, rd->size < ROOM ? rd->size : ROOM);
            reply(u, k < 0 ? (int)k : 0, BODY, k < 0 ? 0 : (size_t)k);
            break;
        }
        case FUSE_READDIR:
            if ((e = node_load(id, &n)) < 0)
                reply(u, e, 0, 0);
            else
                do_readdir(u, &n, (const struct fuse_read_in *)arg, id);
            break;
        case FUSE_STATFS: {
            struct fuse_statfs_out o;
            memset(&o, 0, sizeof o);
            o.st.blocks = volume_blocks;
            o.st.bsize = o.st.frsize = SECTOR;
            o.st.namelen = NAME_LEN;
            reply(u, 0, &o, sizeof o);
            break;
        }
        case FUSE_RELEASE:
        case FUSE_RELEASEDIR:
        case FUSE_FLUSH:
        case FUSE_FSYNC:
        case FUSE_FSYNCDIR:
            reply(u, 0, 0, 0);
            break;
        case FUSE_SETATTR:
        case FUSE_WRITE:
        case FUSE_MKDIR:
        case FUSE_MKNOD:
        case FUSE_SYMLINK:
        case FUSE_LINK:
        case FUSE_UNLINK:
        case FUSE_RMDIR:
        case FUSE_RENAME:
            reply(u, -EROFS, 0, 0);
            break;
        default:
            reply(u, -ENOSYS, 0, 0);    /* xattrs, locks, ...: not here */
            break;
        }
    }
}

/* ---- starting ---- */

static const int allowed[] = {
    SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_mmap, SYS_munmap,
    SYS_mprotect, SYS_madvise, SYS_brk, SYS_futex, SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn,
    SYS_restart_syscall, SYS_getpid, SYS_gettid, SYS_tgkill, SYS_fstat, SYS_newfstatat, SYS_exit, SYS_exit_group,
};

static void usage(void)
{
    fprintf(stderr, "usage: isofs [-d] [-v] [-u USER | -U] [-w SECONDS] [-o OPTS] DEVICE|LABEL=NAME DIR\n"
                    "       isofs -t [-o OPTS] DEVICE|LABEL=NAME     (every file read and its CRC-32)\n"
                    "       isofs -L DEVICE                          (the label)\n");
    exit(2);
}

static int has(const char *opts, const char *o)
{
    size_t l = strlen(o);
    for (const char *p = opts; p; p = strchr(p, ',')) {
        p += *p == ',';
        if (strncmp(p, o, l) == 0 && (p[l] == 0 || p[l] == ','))
            return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *user = "65534:65534", *opts = "";
    int ch, background = 0, wait_s = 0, testing = 0, tell = 0, ready = -1;
    while ((ch = getopt(argc, argv, "dvu:Uw:o:tL")) != -1)
        switch (ch) {
        case 'd': background = 1; break;
        case 'v': verbose = 1; break;
        case 'u': user = optarg; break;
        case 'U': user = 0; break;
        case 'w': wait_s = atoi(optarg); break;
        case 'o': opts = optarg; break;
        case 't': testing = 1; break;
        case 'L': tell = 1; break;
        default: usage();
        }
    if (argc - optind != (testing || tell ? 1 : 2))
        usage();
    const char *src = argv[optind], *dir = argv[optind + 1];
    norock = has(opts, "norock");
    nojoliet = has(opts, "nojoliet");

    char path[300];
    for (;; wait_s--) {
        if (strncmp(src, "LABEL=", 6) == 0) {
            if (find_label(src + 6, path, sizeof path) == 0) {
                src = path;
                break;
            }
            if (wait_s <= 0) {
                fprintf(stderr, "isofs: no disc labelled %s\n", src + 6);
                return 1;
            }
        } else {
            dev = open(src, O_RDONLY | O_CLOEXEC);
            if (dev >= 0) {
                if (volume(wait_s <= 0) == 0)
                    break;
                volume_close();
                if (wait_s <= 0)
                    return 1;
            } else if (wait_s <= 0) {
                fprintf(stderr, "isofs: %s: %s\n", src, strerror(errno));
                return 1;
            }
        }
        sleep(1);
    }
    if (tell) {
        puts(label);
        return 0;
    }
    if (testing)
        return check();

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
    fuse = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    if (fuse < 0) {
        fprintf(stderr, "isofs: /dev/fuse: %s\n", strerror(errno));
        return 1;
    }
    char mo[160];
    snprintf(mo, sizeof mo, "fd=%d,rootmode=40000,user_id=0,group_id=0,allow_other,default_permissions", fuse);
    if (mount(src, dir, "fuse.isofs", MS_RDONLY | MS_NOSUID | MS_NODEV, mo) < 0) {
        fprintf(stderr, "isofs: mounting on %s: %s\n", dir, strerror(errno));
        return 1;
    }
    if (ready >= 0 && !verbose) {       /* the caller's input and output let go ($(isofs -d ...) would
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
    if (user && confine_become("isofs", user, allowed, (int)(sizeof allowed / sizeof allowed[0])) < 0) {
        fprintf(stderr, "isofs: giving up root: %s\n", strerror(errno));
        umount2(dir, MNT_DETACH);
        return 1;
    }
    if (verbose)
        fprintf(stderr, "isofs: %s (%s) on %s\n", src, rock ? "Rock Ridge" : joliet ? "Joliet" : "plain", dir);
    if (ready >= 0) {
        if (write(ready, "m", 1) != 1)
            return 1;
        close(ready);
    }
    return serve();
}

/* rumpfs: removable media's filesystems (ISO 9660, FAT, UDF) served from a
   rump kernel over FUSE (ticket 0126).

   rumpfs [-d] [-r] [-v] [-u USER | -U] [-o OPTS] TYPE DEVICE DIR

   NetBSD's own filesystems (sys/fs/cd9660, msdosfs, udf), unchanged, in a
   rump kernel in this process: DEVICE (a disk, a partition, an image file)
   is its block device, the filesystem is mounted in it, and DIR becomes a
   FUSE mount whose requests (kernel/fs/fuse.c, Linux's protocol) this
   program answers with the rump kernel's system calls. A stick or a CD
   someone handed over is so parsed by a process that holds only that
   device and /dev/fuse, as its own user, with a seccomp filter (lib/confine:
   the isolation goal, tickets 0016 and 0051), never by the kernel.

   TYPE: iso9660 (cd9660), vfat (msdos, fat), udf, or auto (each in turn).
   -r: read-only (ISO 9660 and UDF always are here). -o: uid=N, gid=N,
   umask=, fmask=, dmask= (octal) for FAT's files, which have no owner,
   and for ISO 9660 without Rock Ridge; shortname=upper (FAT: 8.3 names as
   stored; by default lower case, below); FAT's times are local time (the
   zone of TZ or /etc/localtime), tz=UTC or time_offset=MINUTES as Linux's. -u USER (a name or UID[:GID]): the
   user it serves as, by default 65534:65534; -U: stays root (tests). -v:
   each request on stderr. It stays in the foreground until DIR is
   unmounted (then it exits 0); -d: in the background once mounted (the
   mount helpers, mount.vfat and the others: mount(8) returns when the
   filesystem is there, with its error if it is not). The child does it
   all (a rump kernel's threads do not survive a fork).

   The nodes: each nodeid a path in the rump kernel's tree (the kernel
   sends no FORGET: they last as long as this process), renames moving the
   paths of what is beneath. A directory is read whole when opened and
   handed out by index, so READDIR's offsets are stable. NetBSD's
   structures (struct stat, the mount arguments) are declared here as
   NetBSD's headers have them, each member its type: on x86-64 both are
   LP64, so the layouts are the same. NetBSD's errno numbers are
   translated (rumperrno2host.h). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <rump/rump.h>
#include <rump/rumpdefs.h>
#include <rump/rump_syscalls.h>
#include <rump/rumperrno2host.h>

#include "../lib/confine.h"

/* (what Rainyday's <linux/fuse.h> leaves out: the kernel does not send them) */
#ifndef FUSE_INTERRUPT
#define FUSE_INTERRUPT 36
#endif
#ifndef FUSE_BATCH_FORGET
#define FUSE_BATCH_FORGET 42
#endif
#ifndef FUSE_GETATTR_FH
#define FUSE_GETATTR_FH (1 << 0)
#endif
#ifndef FATTR_ATIME_NOW
#define FATTR_ATIME_NOW (1 << 7)
#define FATTR_MTIME_NOW (1 << 8)
#define FATTR_LOCKOWNER (1 << 9)
#endif

/* librumpuser's dl bootstrap and a static program: rumphost.c's reason */
void *__wrap_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode)
{
    (void)file;
    (void)mode;
    return NULL;
}

/* ---- NetBSD's structures (sys/stat.h, sys/mount.h, sys/ucred.h, the
   filesystems' mount headers) ---- */

struct nb_timespec { int64_t tv_sec; long tv_nsec; };
struct nb_stat {
    uint64_t st_dev;
    uint32_t st_mode;
    uint64_t st_ino;
    uint32_t st_nlink, st_uid, st_gid;
    uint64_t st_rdev;
    struct nb_timespec st_atim, st_mtim, st_ctim, st_birthtim;
    int64_t st_size, st_blocks;
    int32_t st_blksize;
    uint32_t st_flags, st_gen, st_spare[2];
};
_Static_assert(sizeof(struct nb_stat) == 152, "NetBSD's struct stat (amd64)");

struct nb_uucred { unsigned short cr_unused; uint32_t cr_uid, cr_gid; short cr_ngroups; uint32_t cr_groups[16]; };
struct nb_export_args30 {
    int ex_flags;
    uint32_t ex_root;
    struct nb_uucred ex_anon;
    void *ex_addr;
    int ex_addrlen;
    void *ex_mask;
    int ex_masklen;
    char *ex_indexfile;
};
struct nb_iso_args {
    const char *fspec;
    struct nb_export_args30 _pad1;
    int flags;
    uint32_t uid, gid, fmask, dmask;
};
#define ISOFSMNT_UID 0x100
#define ISOFSMNT_GID 0x200
struct nb_msdosfs_args {
    char *fspec;
    struct nb_export_args30 _pad1;
    uint32_t uid, gid, mask;
    int flags, version;
    uint32_t dirmask;
    int gmtoff;
};
#define MSDOSFSMNT_VERSIONED 16
#define MSDOSFSMNT_UTF8      32
#define MSDOSFSMNT_VERSION   3
struct nb_udf_args {
    uint32_t version;
    char *fspec;
    int32_t sessionnr;
    uint32_t udfmflags;
    int32_t gmtoff;
    uint32_t anon_uid, anon_gid, nobody_uid, nobody_gid, sector_size;
    uint8_t reserved[32];
};
#define UDFMNT_VERSION 1
struct nb_statvfs {                     /* (the counts: the rest is not read) */
    unsigned long f_flag, f_bsize, f_frsize, f_iosize;
    uint64_t f_blocks, f_bfree, f_bavail, f_bresvd;
    uint64_t f_files, f_ffree, f_favail, f_fresvd;
    uint64_t syncr, syncw, asyncr, asyncw;
    int32_t f_fsidx[2];
    unsigned long f_fsid, f_namemax;
    uint32_t f_owner;
    uint64_t f_spare[4];
    char names[32 + 3 * 1024];
};
#define NB_AT_FDCWD (-100)
#define NB_AT_SYMLINK_NOFOLLOW 0x200
#define NB_UTIME_NOW  ((1l << 30) - 1)
#define NB_UTIME_OMIT ((1l << 30) - 2)

#define ROOT "/m"                       /* where the filesystem is, in the rump kernel */

static int verbose, ready = -1;
static int fuse = -1;

static int err(void) { return -rump_errno2host(errno); }

/* ---- nodes ---- */

struct node { char *path; };
static struct node *nodes;
static uint64_t nnodes, cap;

static uint64_t node_find(const char *path)
{
    for (uint64_t i = 1; i < nnodes; i++)
        if (nodes[i].path && strcmp(nodes[i].path, path) == 0)
            return i;
    return 0;
}

static uint64_t node_get(const char *path)
{
    uint64_t id = node_find(path);
    if (id)
        return id;
    if (nnodes == cap) {
        cap = cap ? cap * 2 : 256;
        nodes = realloc(nodes, cap * sizeof *nodes);
        if (!nodes) {
            fprintf(stderr, "rumpfs: out of memory\n");
            exit(1);
        }
    }
    nodes[nnodes].path = strdup(path);
    return nnodes++;
}

static const char *path_of(uint64_t id)
{
    return id && id < nnodes && nodes[id].path ? nodes[id].path : 0;
}

/* a name beneath a node, in buf; 0 if too long or the node is unknown */
static const char *child(uint64_t dir, const char *name, char *buf, size_t n)
{
    const char *d = path_of(dir);
    if (!d || strchr(name, '/'))
        return 0;
    int k = snprintf(buf, n, "%s/%s", d, name);
    return k > 0 && (size_t)k < n ? buf : 0;
}

/* a path gone (unlinked, removed, renamed over): its node and those beneath */
static void forget_path(const char *p)
{
    size_t l = strlen(p);
    for (uint64_t i = 2; i < nnodes; i++)
        if (nodes[i].path && strncmp(nodes[i].path, p, l) == 0 && (nodes[i].path[l] == 0 || nodes[i].path[l] == '/')) {
            free(nodes[i].path);
            nodes[i].path = 0;
        }
}

/* a rename: the paths beneath from moved too */
static void move_path(const char *from, const char *to)
{
    size_t l = strlen(from), tl = strlen(to);
    for (uint64_t i = 2; i < nnodes; i++) {
        char *p = nodes[i].path;
        if (p && strncmp(p, from, l) == 0 && (p[l] == 0 || p[l] == '/')) {
            char *q = malloc(tl + strlen(p + l) + 1);
            if (!q)
                continue;
            memcpy(q, to, tl);
            strcpy(q + tl, p + l);
            free(p);
            nodes[i].path = q;
        }
    }
}

static void attr_of(const struct nb_stat *s, struct fuse_attr *a)
{
    memset(a, 0, sizeof *a);
    a->ino = s->st_ino;
    a->size = (uint64_t)s->st_size;
    a->blocks = (uint64_t)s->st_blocks;
    a->atime = (uint64_t)s->st_atim.tv_sec;
    a->mtime = (uint64_t)s->st_mtim.tv_sec;
    a->ctime = (uint64_t)s->st_ctim.tv_sec;
    a->atimensec = (uint32_t)s->st_atim.tv_nsec;
    a->mtimensec = (uint32_t)s->st_mtim.tv_nsec;
    a->ctimensec = (uint32_t)s->st_ctim.tv_nsec;
    a->mode = s->st_mode;               /* (NetBSD's type and permission bits are Linux's) */
    a->nlink = s->st_nlink;
    a->uid = s->st_uid;
    a->gid = s->st_gid;
    a->rdev = (uint32_t)s->st_rdev;
    a->blksize = s->st_blksize > 0 ? (uint32_t)s->st_blksize : 4096;
}

static int lstat_path(const char *p, struct nb_stat *s)
{
    return rump_sys_lstat(p, (struct stat *)s) < 0 ? err() : 0;
}

/* ---- answers ---- */

static char out[sizeof(struct fuse_out_header) + (128u << 10) + 4096];

static void reply(uint64_t unique, int error, const void *data, size_t len)
{
    struct fuse_out_header *h = (struct fuse_out_header *)out;
    if (error)
        len = 0;
    h->len = (uint32_t)(sizeof *h + len);
    h->error = error;
    h->unique = unique;
    if (len && data != out + sizeof *h)
        memmove(out + sizeof *h, data, len);
    if (write(fuse, out, h->len) != (ssize_t)h->len && errno != ENOENT)
        fprintf(stderr, "rumpfs: an answer not taken: %s\n", strerror(errno));
}

/* LOOKUP, MKDIR, MKNOD, SYMLINK, LINK: the entry for path */
static void reply_entry(uint64_t unique, const char *path)
{
    struct nb_stat s;
    int r = lstat_path(path, &s);
    if (r < 0) {
        reply(unique, r, 0, 0);
        return;
    }
    struct fuse_entry_out e;
    memset(&e, 0, sizeof e);
    e.nodeid = node_get(path);
    attr_of(&s, &e.attr);
    reply(unique, 0, &e, sizeof e);
}

static void reply_attr(uint64_t unique, const struct nb_stat *s)
{
    struct fuse_attr_out a;
    memset(&a, 0, sizeof a);
    attr_of(s, &a.attr);
    reply(unique, 0, &a, sizeof a);
}

/* ---- FAT's short names ----
   NetBSD's msdosfs shows a name that has only its 8.3 form as stored,
   upper case, and does not read the NT flags (a short name's "lower case"
   bits, which Linux and Windows set for "hello.txt"): so such names are
   shown in lower case, as Linux's vfat with shortname=lower (its default
   until 2.6.32). Lookups are case-insensitive on FAT, so either spelling
   finds the file; a long name is shown as it is. -o shortname=upper: as
   NetBSD shows them. */
static int fat, lower = 1;

static int short_char(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr("!#$%&'()-@^_`{}~", c));
}

static void lower_short(char *n)
{
    size_t l = strlen(n), base = 0, ext = 0;
    int dot = 0;
    if (strcmp(n, ".") == 0 || strcmp(n, "..") == 0)
        return;
    for (size_t i = 0; i < l; i++) {
        if (n[i] == '.' && !dot && i > 0) {
            dot = 1;
            continue;
        }
        if (!short_char((unsigned char)n[i]))
            return;                     /* (lower case, a space, a second dot, UTF-8: a long name) */
        if (dot)
            ext++;
        else
            base++;
    }
    if (base == 0 || base > 8 || ext > 3 || (dot && ext == 0))
        return;
    for (size_t i = 0; i < l; i++)
        if (n[i] >= 'A' && n[i] <= 'Z')
            n[i] = (char)(n[i] - 'A' + 'a');
}

/* ---- directories: read whole when opened ---- */

struct dirent_kept { uint64_t ino; uint32_t type; char *name; };
struct dirh { struct dirent_kept *e; size_t n; };

static long read_dir(const char *path, struct dirh **out_d)
{
    int fd = rump_sys_open(path, RUMP_O_RDONLY | RUMP_O_DIRECTORY);
    if (fd < 0)
        return err();
    struct dirh *d = calloc(1, sizeof *d);
    size_t cap_e = 0;
    static char buf[65536];
    long r = 0;
    for (;;) {
        int got = rump_sys_getdents(fd, buf, sizeof buf);
        if (got < 0) {
            r = err();
            break;
        }
        if (got == 0)
            break;
        for (int at = 0; at < got;) {
            struct rump_dirent *de = (struct rump_dirent *)(buf + at);
            if (de->d_reclen == 0)
                break;
            at += de->d_reclen;
            if (d->n == cap_e) {
                cap_e = cap_e ? cap_e * 2 : 64;
                d->e = realloc(d->e, cap_e * sizeof *d->e);
            }
            d->e[d->n].ino = de->d_fileno;
            d->e[d->n].type = de->d_type;  /* (DT_ values are Linux's) */
            d->e[d->n].name = strndup(de->d_name, de->d_namlen);
            if (fat && lower && d->e[d->n].name)
                lower_short(d->e[d->n].name);
            d->n++;
        }
    }
    rump_sys_close(fd);
    if (r < 0) {
        for (size_t i = 0; i < d->n; i++)
            free(d->e[i].name);
        free(d->e);
        free(d);
        return r;
    }
    *out_d = d;
    return 0;
}

static void readdir_reply(uint64_t unique, struct dirh *d, uint64_t off, uint32_t size)
{
    char *p = out + sizeof(struct fuse_out_header);
    size_t len = 0;
    if (size > sizeof out - sizeof(struct fuse_out_header))
        size = sizeof out - sizeof(struct fuse_out_header);
    for (uint64_t i = off; i < d->n; i++) {
        size_t nl = strlen(d->e[i].name), rec = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + nl);
        if (len + rec > size)
            break;
        struct fuse_dirent *fd = (struct fuse_dirent *)(p + len);
        memset(fd, 0, rec);
        fd->ino = d->e[i].ino;
        fd->off = i + 1;
        fd->namelen = (uint32_t)nl;
        fd->type = d->e[i].type;
        memcpy(fd->name, d->e[i].name, nl);
        len += rec;
    }
    reply(unique, 0, p, len);
}

/* ---- FAT's FSInfo ----
   NetBSD's msdosfs keeps FSInfo's free count only when the sector holds
   all four of its signatures, the last at byte 1020, which mkfs.fat and
   others do not write; then it leaves the count as it found it, and after
   its writes it is wrong (fsck.fat: "Free cluster summary wrong"; Linux
   would show it in df). So before the first change to such a filesystem
   the count is set to 0xFFFFFFFF, "unknown" in Microsoft's FAT
   specification, which the next system to mount it computes (fsck.fat
   accepts it). FSInfo's sector is nothing NetBSD then reads or writes.
   Around NetBSD's code, not a patch to it (the owner's rule). */
static int fatfd = -1;                  /* (the device, FAT read-write: opened before confining) */

static void fsinfo_unknown(void)
{
    static int done;
    if (done || fatfd < 0)
        return;
    done = 1;
    uint8_t bs[512], fi[1024];
    if (pread(fatfd, bs, sizeof bs, 0) != (ssize_t)sizeof bs)
        return;
    unsigned bps = bs[11] | bs[12] << 8, sec = bs[48] | bs[49] << 8, fatsz16 = bs[22] | bs[23] << 8;
    if (fatsz16 != 0 || bps < 512 || bps > 4096 || sec == 0 || sec == 0xFFFF)
        return;                         /* (FAT12/16: no FSInfo) */
    off_t at = (off_t)sec * bps;
    if (pread(fatfd, fi, sizeof fi, at) != (ssize_t)sizeof fi)
        return;
    if (memcmp(fi, "RRaA", 4) != 0 || memcmp(fi + 484, "rrAa", 4) != 0 || memcmp(fi + 508, "\0\0\125\252", 4) != 0)
        return;                         /* (not FSInfo) */
    if (memcmp(fi + 1020, "\0\0\125\252", 4) == 0)
        return;                         /* (msdosfs keeps it itself) */
    static const uint8_t unknown[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
    if (pwrite(fatfd, unknown, 4, at + 488) == 4)
        fsync(fatfd);
}

/* ---- the requests ---- */

static int open_flags(uint32_t f)
{
    int acc = f & O_ACCMODE;
    int r = acc == O_WRONLY ? RUMP_O_WRONLY : acc == O_RDWR ? RUMP_O_RDWR : RUMP_O_RDONLY;
    if (f & O_APPEND)
        r |= RUMP_O_APPEND;
    if (f & O_TRUNC)
        r |= RUMP_O_TRUNC;
    return r;
}

static int readonly, unmounted;

static int serve(void)
{
    static char in[(128u << 10) + 8192];
    char p1[4096], p2[4096];
    for (;;) {
        ssize_t got = read(fuse, in, sizeof in);
        if (got < 0 && (errno == ENODEV || errno == ENOTCONN))
            return 0;                   /* unmounted */
        if (got < 0 && errno == EINTR)
            continue;
        if (got < (ssize_t)sizeof(struct fuse_in_header)) {
            fprintf(stderr, "rumpfs: reading a request: %s\n", got < 0 ? strerror(errno) : "short");
            return 1;
        }
        struct fuse_in_header *h = (struct fuse_in_header *)in;
        char *arg = in + sizeof *h;
        uint64_t u = h->unique, id = h->nodeid;
        const char *path = path_of(id);
        if (verbose)
            fprintf(stderr, "rumpfs: request %u node %llu (%s)\n", h->opcode, (unsigned long long)id,
                    path ? path : "?");
        if (!path && h->opcode != FUSE_INIT && h->opcode != FUSE_DESTROY && h->opcode != FUSE_FORGET &&
            h->opcode != FUSE_BATCH_FORGET && h->opcode != FUSE_RELEASE && h->opcode != FUSE_RELEASEDIR &&
            h->opcode != FUSE_INTERRUPT) {
            reply(u, -ENOENT, 0, 0);
            continue;
        }
        struct nb_stat s;
        int r;
        switch (h->opcode) {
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
            /* the filesystem unmounted in the rump kernel first (FAT's
               delayed writes: the FAT, FSInfo), then the answer: the
               kernel's umount waits for it, so the device is whole when
               umount returns */
            if (rump_sys_unmount(ROOT, 0) < 0)
                fprintf(stderr, "rumpfs: unmounting: %s\n", strerror(rump_errno2host(errno)));
            unmounted = 1;
            reply(u, 0, 0, 0);
            return 0;
        case FUSE_FORGET:
        case FUSE_BATCH_FORGET:
        case FUSE_INTERRUPT:
            break;                      /* (no answer) */
        case FUSE_LOOKUP:
            if (!child(id, arg, p1, sizeof p1))
                reply(u, -ENAMETOOLONG, 0, 0);
            else
                reply_entry(u, p1);
            break;
        case FUSE_GETATTR: {
            struct fuse_getattr_in *g = (struct fuse_getattr_in *)arg;
            if (g->getattr_flags & FUSE_GETATTR_FH)
                r = rump_sys_fstat((int)g->fh, (struct stat *)&s) < 0 ? err() : 0;
            else
                r = lstat_path(path, &s);
            if (r < 0)
                reply(u, r, 0, 0);
            else
                reply_attr(u, &s);
            break;
        }
        case FUSE_SETATTR: {
            struct fuse_setattr_in *a = (struct fuse_setattr_in *)arg;
            r = 0;
            if (!readonly && (a->valid & ~(FATTR_FH | FATTR_LOCKOWNER)))
                fsinfo_unknown();
            if (readonly && (a->valid & ~(FATTR_FH | FATTR_LOCKOWNER)))
                r = -EROFS;
            if (!r && (a->valid & FATTR_MODE) && rump_sys_chmod(path, a->mode & 07777) < 0)
                r = err();
            if (!r && (a->valid & (FATTR_UID | FATTR_GID)) &&
                rump_sys_lchown(path, (a->valid & FATTR_UID) ? a->uid : (uint32_t)-1,
                                (a->valid & FATTR_GID) ? a->gid : (uint32_t)-1) < 0)
                r = err();
            if (!r && (a->valid & FATTR_SIZE) &&
                ((a->valid & FATTR_FH) ? rump_sys_ftruncate((int)a->fh, (off_t)a->size)
                                       : rump_sys_truncate(path, (off_t)a->size)) < 0)
                r = err();
            if (!r && (a->valid & (FATTR_ATIME | FATTR_MTIME))) {
                struct nb_timespec t[2] = { { 0, NB_UTIME_OMIT }, { 0, NB_UTIME_OMIT } };
                if (a->valid & FATTR_ATIME_NOW)
                    t[0].tv_nsec = NB_UTIME_NOW;
                else if (a->valid & FATTR_ATIME)
                    t[0] = (struct nb_timespec){ (int64_t)a->atime, a->atimensec };
                if (a->valid & FATTR_MTIME_NOW)
                    t[1].tv_nsec = NB_UTIME_NOW;
                else if (a->valid & FATTR_MTIME)
                    t[1] = (struct nb_timespec){ (int64_t)a->mtime, a->mtimensec };
                if (rump_sys_utimensat(NB_AT_FDCWD, path, (const struct timespec *)t, NB_AT_SYMLINK_NOFOLLOW) < 0)
                    r = err();
            }
            if (!r)
                r = lstat_path(path, &s);
            if (r < 0)
                reply(u, r, 0, 0);
            else
                reply_attr(u, &s);
            break;
        }
        case FUSE_READLINK: {
            static char t[4096];
            ssize_t n = rump_sys_readlink(path, t, sizeof t);
            reply(u, n < 0 ? err() : 0, t, n < 0 ? 0 : (size_t)n);
            break;
        }
        case FUSE_OPEN: {
            struct fuse_open_in *o = (struct fuse_open_in *)arg;
            if (readonly && (o->flags & O_ACCMODE) != O_RDONLY) {
                reply(u, -EROFS, 0, 0);
                break;
            }
            int fd = rump_sys_open(path, open_flags(o->flags));
            if (fd < 0) {
                reply(u, err(), 0, 0);
                break;
            }
            struct fuse_open_out oo;
            memset(&oo, 0, sizeof oo);
            oo.fh = (uint64_t)fd;
            reply(u, 0, &oo, sizeof oo);
            break;
        }
        case FUSE_READ: {
            struct fuse_read_in *rd = (struct fuse_read_in *)arg;
            char *b = out + sizeof(struct fuse_out_header);
            size_t want = rd->size;
            if (want > sizeof out - sizeof(struct fuse_out_header))
                want = sizeof out - sizeof(struct fuse_out_header);
            size_t done = 0;
            ssize_t n = 0;
            while (done < want) {       /* (a short read only at the end) */
                n = rump_sys_pread((int)rd->fh, b + done, want - done, (off_t)(rd->offset + done));
                if (n <= 0)
                    break;
                done += (size_t)n;
            }
            if (n < 0 && done == 0)
                reply(u, err(), 0, 0);
            else
                reply(u, 0, b, done);
            break;
        }
        case FUSE_WRITE: {
            if (!readonly)
                fsinfo_unknown();
            struct fuse_write_in *w = (struct fuse_write_in *)arg;
            const char *data = arg + sizeof *w;
            size_t done = 0;
            ssize_t n = 0;
            while (done < w->size) {
                n = rump_sys_pwrite((int)w->fh, data + done, w->size - done, (off_t)(w->offset + done));
                if (n <= 0)
                    break;
                done += (size_t)n;
            }
            if (n < 0 && done == 0) {
                reply(u, err(), 0, 0);
                break;
            }
            struct fuse_write_out wo = { (uint32_t)done, 0 };
            reply(u, 0, &wo, sizeof wo);
            break;
        }
        case FUSE_RELEASE: {
            struct fuse_release_in *rl = (struct fuse_release_in *)arg;
            rump_sys_close((int)rl->fh);
            reply(u, 0, 0, 0);
            break;
        }
        case FUSE_FLUSH:
            reply(u, 0, 0, 0);
            break;
        case FUSE_FSYNC:
        case FUSE_FSYNCDIR: {
            struct fuse_fsync_in *f = (struct fuse_fsync_in *)arg;
            if (h->opcode == FUSE_FSYNCDIR || readonly)
                r = 0;
            else
                r = rump_sys_fsync((int)f->fh) < 0 ? err() : 0;
            reply(u, r, 0, 0);
            break;
        }
        case FUSE_OPENDIR: {
            struct dirh *d = 0;
            long rr = read_dir(path, &d);
            if (rr < 0) {
                reply(u, (int)rr, 0, 0);
                break;
            }
            struct fuse_open_out oo;
            memset(&oo, 0, sizeof oo);
            oo.fh = (uint64_t)(uintptr_t)d;
            reply(u, 0, &oo, sizeof oo);
            break;
        }
        case FUSE_READDIR: {
            struct fuse_read_in *rd = (struct fuse_read_in *)arg;
            readdir_reply(u, (struct dirh *)(uintptr_t)rd->fh, rd->offset, rd->size);
            break;
        }
        case FUSE_RELEASEDIR: {
            struct fuse_release_in *rl = (struct fuse_release_in *)arg;
            struct dirh *d = (struct dirh *)(uintptr_t)rl->fh;
            if (d) {
                for (size_t i = 0; i < d->n; i++)
                    free(d->e[i].name);
                free(d->e);
                free(d);
            }
            reply(u, 0, 0, 0);
            break;
        }
        case FUSE_STATFS: {
            static struct nb_statvfs v;
            struct fuse_statfs_out so;
            if (rump_sys_statvfs1(ROOT, (struct statvfs *)&v, 1) < 0) {
                reply(u, err(), 0, 0);
                break;
            }
            memset(&so, 0, sizeof so);
            so.st.blocks = v.f_blocks;
            so.st.bfree = v.f_bfree;
            so.st.bavail = v.f_bavail;
            so.st.files = v.f_files;
            so.st.ffree = v.f_ffree;
            so.st.bsize = (uint32_t)v.f_bsize;
            so.st.frsize = (uint32_t)(v.f_frsize ? v.f_frsize : v.f_bsize);
            so.st.namelen = (uint32_t)(v.f_namemax ? v.f_namemax : 255);
            reply(u, 0, &so, sizeof so);
            break;
        }
        case FUSE_MKDIR: {
            if (!readonly)
                fsinfo_unknown();
            struct fuse_mkdir_in *m = (struct fuse_mkdir_in *)arg;
            if (readonly)
                r = -EROFS;
            else if (!child(id, arg + sizeof *m, p1, sizeof p1))
                r = -ENAMETOOLONG;
            else
                r = rump_sys_mkdir(p1, m->mode & 07777 & ~m->umask) < 0 ? err() : 0;
            if (r < 0)
                reply(u, r, 0, 0);
            else
                reply_entry(u, p1);
            break;
        }
        case FUSE_MKNOD: {
            if (!readonly)
                fsinfo_unknown();
            struct fuse_mknod_in *m = (struct fuse_mknod_in *)arg;
            uint32_t mode = m->mode & ~(m->umask & 07777);
            if (readonly)
                r = -EROFS;
            else if (!child(id, arg + sizeof *m, p1, sizeof p1))
                r = -ENAMETOOLONG;
            else if ((mode & S_IFMT) == S_IFREG) {
                int fd = rump_sys_open(p1, RUMP_O_WRONLY | RUMP_O_CREAT | RUMP_O_EXCL, mode & 07777);
                r = fd < 0 ? err() : 0;
                if (fd >= 0)
                    rump_sys_close(fd);
            } else
                r = rump_sys_mknod(p1, mode, m->rdev) < 0 ? err() : 0;
            if (r < 0)
                reply(u, r, 0, 0);
            else
                reply_entry(u, p1);
            break;
        }
        case FUSE_SYMLINK: {
            if (!readonly)
                fsinfo_unknown();
            const char *name = arg, *target = arg + strlen(arg) + 1;
            if (readonly)
                r = -EROFS;
            else if (!child(id, name, p1, sizeof p1))
                r = -ENAMETOOLONG;
            else
                r = rump_sys_symlink(target, p1) < 0 ? err() : 0;
            if (r < 0)
                reply(u, r, 0, 0);
            else
                reply_entry(u, p1);
            break;
        }
        case FUSE_LINK: {
            if (!readonly)
                fsinfo_unknown();
            struct fuse_link_in *l = (struct fuse_link_in *)arg;
            const char *from = path_of(l->oldnodeid);
            if (readonly)
                r = -EROFS;
            else if (!from)
                r = -ENOENT;
            else if (!child(id, arg + sizeof *l, p1, sizeof p1))
                r = -ENAMETOOLONG;
            else
                r = rump_sys_link(from, p1) < 0 ? err() : 0;
            if (r < 0)
                reply(u, r, 0, 0);
            else
                reply_entry(u, p1);
            break;
        }
        case FUSE_UNLINK:
        case FUSE_RMDIR:
            if (!readonly)
                fsinfo_unknown();
            if (readonly)
                r = -EROFS;
            else if (!child(id, arg, p1, sizeof p1))
                r = -ENAMETOOLONG;
            else
                r = (h->opcode == FUSE_RMDIR ? rump_sys_rmdir(p1) : rump_sys_unlink(p1)) < 0 ? err() : 0;
            if (r == 0)
                forget_path(p1);
            reply(u, r, 0, 0);
            break;
        case FUSE_RENAME: {
            if (!readonly)
                fsinfo_unknown();
            struct fuse_rename_in *rn = (struct fuse_rename_in *)arg;
            const char *on = arg + sizeof *rn, *nn = on + strlen(on) + 1;
            if (readonly)
                r = -EROFS;
            else if (!child(id, on, p1, sizeof p1) || !child(rn->newdir, nn, p2, sizeof p2))
                r = -ENOENT;
            else
                r = rump_sys_rename(p1, p2) < 0 ? err() : 0;
            if (r == 0) {
                forget_path(p2);        /* (what was there: replaced) */
                move_path(p1, p2);
            }
            reply(u, r, 0, 0);
            break;
        }
        default:
            reply(u, -ENOSYS, 0, 0);    /* xattrs, locks, fallocate, ...: not here */
            break;
        }
    }
}

/* ---- mounting ---- */

static unsigned long opt(const char *opts, const char *name, int base, unsigned long dflt)
{
    size_t l = strlen(name);
    for (const char *p = opts; p && *p;) {
        if (strncmp(p, name, l) == 0 && p[l] == '=')
            return strtoul(p + l + 1, 0, base);
        p = strchr(p, ',');
        if (p)
            p++;
    }
    return dflt;
}

/* FAT keeps local time. As Linux's vfat (which uses the system's time
   zone): the local offset now, east of UTC in seconds (NetBSD's gmtoff:
   added when written, taken off when read); -o tz=UTC: none;
   -o time_offset=MINUTES: that. (Read before the confinement: TZ or
   /etc/localtime.) */
static int fat_gmtoff(const char *opts)
{
    if (strstr(opts, "tz=UTC"))
        return 0;
    for (const char *p = opts; p && *p;) {
        if (strncmp(p, "time_offset=", 12) == 0)
            return (int)strtol(p + 12, 0, 10) * 60;
        p = strchr(p, ',');
        if (p)
            p++;
    }
    time_t now = time(0);
    struct tm tm;
    return localtime_r(&now, &tm) ? (int)tm.tm_gmtoff : 0;
}

static int mount_type(const char *type, const char *opts, int ro)
{
    uint32_t uid = (uint32_t)opt(opts, "uid", 10, 0), gid = (uint32_t)opt(opts, "gid", 10, 0);
    uint32_t um = (uint32_t)opt(opts, "umask", 8, 022);
    uint32_t fm = (uint32_t)opt(opts, "fmask", 8, um), dm = (uint32_t)opt(opts, "dmask", 8, um);
    if (strcmp(type, "iso9660") == 0 || strcmp(type, "cd9660") == 0) {
        struct nb_iso_args a;
        memset(&a, 0, sizeof a);
        a.fspec = "/dev/disk";
        a.uid = uid;
        a.gid = gid;
        a.fmask = 0777 & ~fm;
        a.dmask = 0777 & ~dm;
        if (strstr(opts, "uid="))
            a.flags |= ISOFSMNT_UID;
        if (strstr(opts, "gid="))
            a.flags |= ISOFSMNT_GID;
        return rump_sys_mount("cd9660", ROOT, RUMP_MNT_RDONLY, &a, sizeof a);
    }
    if (strcmp(type, "vfat") == 0 || strcmp(type, "msdos") == 0 || strcmp(type, "fat") == 0) {
        struct nb_msdosfs_args a;
        memset(&a, 0, sizeof a);
        a.fspec = "/dev/disk";
        a.uid = uid;
        a.gid = gid;
        a.mask = 0777 & ~fm;
        a.dirmask = 0777 & ~dm;
        a.flags = MSDOSFSMNT_VERSIONED | MSDOSFSMNT_UTF8;
        a.version = MSDOSFSMNT_VERSION;
        a.gmtoff = fat_gmtoff(opts);
        return rump_sys_mount("msdos", ROOT, ro ? RUMP_MNT_RDONLY : 0, &a, sizeof a);
    }
    if (strcmp(type, "udf") == 0) {
        struct nb_udf_args a;
        memset(&a, 0, sizeof a);
        a.version = UDFMNT_VERSION;
        a.fspec = "/dev/disk";
        a.anon_uid = uid;
        a.anon_gid = gid;
        a.nobody_uid = a.nobody_gid = (uint32_t)-1;
        a.sessionnr = -1;               /* (the last session) */
        return rump_sys_mount("udf", ROOT, RUMP_MNT_RDONLY, &a, sizeof a);
    }
    errno = 0;
    return -2;
}

static const int allowed[] = {
    SYS_read, SYS_write, SYS_readv, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_pwrite64,
    SYS_preadv, SYS_pwritev, SYS_fsync, SYS_fdatasync, SYS_poll, SYS_ppoll, SYS_mmap, SYS_munmap,
    SYS_mprotect, SYS_madvise, SYS_brk, SYS_futex, SYS_clone, SYS_clone3, SYS_set_robust_list,
    SYS_rseq, SYS_sched_yield, SYS_sched_getaffinity, SYS_rt_sigaction, SYS_rt_sigprocmask,
    SYS_rt_sigreturn, SYS_restart_syscall, SYS_nanosleep, SYS_clock_nanosleep, SYS_clock_gettime,
    SYS_clock_getres, SYS_gettimeofday, SYS_getrandom, SYS_getpid, SYS_gettid, SYS_tgkill,
    SYS_fstat, SYS_newfstatat, SYS_exit, SYS_exit_group,
};

static void usage(void)
{
    fprintf(stderr, "usage: rumpfs [-r] [-v] [-u USER | -U] [-o OPTS] iso9660|vfat|udf|auto DEVICE DIR\n");
    exit(2);
}

/* the sector size of a UDF image: its anchor volume descriptor pointer
   (tag identifier 2, the tag's own location 256) at sector 256. NetBSD's
   udf takes the sector size from the disk, and rump's block device says
   512 unless RUMP_BLKSECTSHIFT is set before rump_init: an optical image
   (2048) was 'no udf filesystem'. 0: no UDF anchor found */
static int udf_sector_shift(const char *dev)
{
    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    static const int shifts[] = { 11, 9, 12 };   /* (optical first) */
    int found = 0;
    for (unsigned i = 0; i < 3 && !found; i++) {
        unsigned char t[16];
        if (pread(fd, t, sizeof t, (off_t)256 << shifts[i]) == (ssize_t)sizeof t &&
            t[0] == 2 && t[1] == 0 && (t[12] | t[13] << 8 | t[14] << 16 | (uint32_t)t[15] << 24) == 256)
            found = shifts[i];
    }
    close(fd);
    return found;
}

int main(int argc, char **argv)
{
    const char *user = "65534:65534", *opts = "";
    int ch;
    int daemon = 0;
    while ((ch = getopt(argc, argv, "drvu:Uo:")) != -1)
        switch (ch) {
        case 'd': daemon = 1; break;
        case 'r': readonly = 1; break;
        case 'v': verbose = 1; break;
        case 'u': user = optarg; break;
        case 'U': user = 0; break;
        case 'o': opts = optarg; break;
        default: usage();
        }
    if (argc - optind != 3)
        usage();
    const char *type = argv[optind], *dev = argv[optind + 1], *dir = argv[optind + 2];
    if (strstr(opts, "ro") == opts || strstr(opts, ",ro"))
        readonly = 1;

    if (daemon) {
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
    struct stat ds;
    if (stat(dev, &ds) < 0) {
        fprintf(stderr, "rumpfs: %s: %s\n", dev, strerror(errno));
        return 1;
    }
    if (!getenv("RUMP_MEMLIMIT"))
        setenv("RUMP_MEMLIMIT", "64m", 1);
    if (!getenv("RUMP_NCPU"))
        setenv("RUMP_NCPU", "1", 1);
    if ((!strcmp(type, "udf") || !strcmp(type, "auto")) && !getenv("RUMP_BLKSECTSHIFT")) {
        int sh = udf_sector_shift(dev);
        if (sh > 9) {
            char b[12];
            snprintf(b, sizeof b, "%d", sh);
            setenv("RUMP_BLKSECTSHIFT", b, 1);
        }
    }
    if ((errno = rump_init()) != 0) {
        fprintf(stderr, "rumpfs: rump_init: %s\n", strerror(errno));
        return 1;
    }
    /* the device: a block device in the rump kernel (opened now, read-write
       if it may be, held: librumpuser's rumpblk) */
    int er = rump_pub_etfs_register("/dev/disk", dev, RUMP_ETFS_BLK);
    if (er != 0) {                      /* (a NetBSD errno) */
        fprintf(stderr, "rumpfs: %s: %s\n", dev, strerror(rump_errno2host(er)));
        return 1;
    }
    rump_sys_mkdir(ROOT, 0755);
    static const char *const types[] = { "iso9660", "udf", "vfat" };
    const char *got = 0;
    int ro = readonly, r = -1, e = 0;
    for (unsigned i = 0; i < 3 && !got; i++) {
        const char *t = strcmp(type, "auto") == 0 ? types[i] : type;
        r = mount_type(t, opts, ro);
        if (r == -2) {
            fprintf(stderr, "rumpfs: %s: not a type served here\n", type);
            return 2;
        }
        if (r == 0)
            got = t;
        else if (!e || strcmp(type, "auto") != 0)
            e = rump_errno2host(errno);
        if (strcmp(type, "auto") != 0)
            break;
    }
    if (!got) {
        fprintf(stderr, "rumpfs: %s: no %s filesystem (%s)\n", dev, type, strerror(e));
        return 1;
    }
    if (strcmp(got, "vfat") != 0)
        readonly = 1;                   /* (ISO 9660 and UDF: read-only here) */
    else
        fat = 1;
    if (strstr(opts, "shortname=upper"))
        lower = 0;

    if (!readonly)
        fatfd = open(dev, O_RDWR | O_CLOEXEC);
    fuse = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    if (fuse < 0) {
        fprintf(stderr, "rumpfs: /dev/fuse: %s\n", strerror(errno));
        return 1;
    }
    nodes = 0;
    node_get("");                       /* (nodeid 0: none) */
    node_get(ROOT);                     /* FUSE_ROOT_ID */
    char mo[160];
    snprintf(mo, sizeof mo, "fd=%d,rootmode=40000,user_id=0,group_id=0,allow_other,default_permissions", fuse);
    char fstype[32];
    snprintf(fstype, sizeof fstype, "fuseblk.%s", got);
    if (mount(dev, dir, fstype, readonly ? MS_RDONLY : 0, mo) < 0) {
        fprintf(stderr, "rumpfs: mounting on %s: %s\n", dir, strerror(errno));
        return 1;
    }
    if (user && confine_become("rumpfs", user, allowed, (int)(sizeof allowed / sizeof allowed[0])) < 0) {
        fprintf(stderr, "rumpfs: giving up root: %s\n", strerror(errno));
        umount2(dir, MNT_DETACH);
        return 1;
    }
    if (verbose)
        fprintf(stderr, "rumpfs: %s (%s%s) on %s\n", dev, got, readonly ? ", read-only" : "", dir);
    if (ready >= 0) {
        if (write(ready, "m", 1) != 1)
            return 1;
        close(ready);
    }
    r = serve();
    if (!unmounted && rump_sys_unmount(ROOT, 0) < 0)    /* (the server's own end: FAT's last writes) */
        fprintf(stderr, "rumpfs: unmounting: %s\n", strerror(rump_errno2host(errno)));
    return r;
}

/* Rainyday uapi: <linux/fuse.h>, filesystems served by a process
   (kernel/fs/fuse.c). The server opens /dev/fuse, mounts with
   "fd=N,rootmode=...,user_id=...,group_id=..." as the data, then reads the
   kernel's requests from the descriptor and writes its answers to it: a
   header and the operation's arguments in, a header and the result out.
   Numbers and layouts are Linux's (facts of its ABI, protocol 7.31: what
   libfuse 2 and 3, fuse2fs and ntfs-3g speak), and must stay equal to
   Linux's. Only what Rainyday's kernel sends or reads is here; what Linux
   has beyond it is named where it would go. */
#ifndef _LINUX_FUSE_H
#define _LINUX_FUSE_H

#include <stdint.h>

#define FUSE_KERNEL_VERSION 7
#define FUSE_KERNEL_MINOR_VERSION 31    /* what the kernel offers; the server may answer lower (12 at least) */

#define FUSE_ROOT_ID 1

struct fuse_attr {
    uint64_t ino;
    uint64_t size;
    uint64_t blocks;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t atimensec;
    uint32_t mtimensec;
    uint32_t ctimensec;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint32_t rdev;
    uint32_t blksize;
    uint32_t flags;
};

struct fuse_kstatfs {
    uint64_t blocks;
    uint64_t bfree;
    uint64_t bavail;
    uint64_t files;
    uint64_t ffree;
    uint32_t bsize;
    uint32_t namelen;
    uint32_t frsize;
    uint32_t padding;
    uint32_t spare[6];
};

/* (struct fuse_file_lock, FUSE_LK_*, the ioctl, poll, notify and
   passthrough flags: not used) */

/* setattr's valid bits */
#define FATTR_MODE      (1 << 0)
#define FATTR_UID       (1 << 1)
#define FATTR_GID       (1 << 2)
#define FATTR_SIZE      (1 << 3)
#define FATTR_ATIME     (1 << 4)
#define FATTR_MTIME     (1 << 5)
#define FATTR_FH        (1 << 6)
/* (FATTR_ATIME_NOW, MTIME_NOW, LOCKOWNER, CTIME, KILL_SUIDGID: not sent) */

/* INIT's flags: the kernel offers these */
#define FUSE_BIG_WRITES  (1 << 5)       /* writes up to max_write, not 4 KiB */
#define FUSE_DONT_MASK   (1 << 6)       /* the mode arrives with the umask applied */
/* (ASYNC_READ, POSIX_LOCKS, ATOMIC_O_TRUNC, EXPORT_SUPPORT, readdirplus,
   writeback cache, and the rest: not offered) */

/* fallocate's mode, Linux's own (FALLOC_FL_*) */
#define FUSE_FALLOC_KEEP_SIZE  0x01
#define FUSE_FALLOC_PUNCH_HOLE 0x02
#define FUSE_FALLOC_ZERO_RANGE 0x10

enum fuse_opcode {
    FUSE_LOOKUP      = 1,
    FUSE_FORGET      = 2,               /* (not sent: inodes are kept while mounted) */
    FUSE_GETATTR     = 3,
    FUSE_SETATTR     = 4,
    FUSE_READLINK    = 5,
    FUSE_SYMLINK     = 6,
    FUSE_MKNOD       = 8,
    FUSE_MKDIR       = 9,
    FUSE_UNLINK      = 10,
    FUSE_RMDIR       = 11,
    FUSE_RENAME      = 12,
    FUSE_LINK        = 13,
    FUSE_OPEN        = 14,
    FUSE_READ        = 15,
    FUSE_WRITE       = 16,
    FUSE_STATFS      = 17,
    FUSE_RELEASE     = 18,
    FUSE_FSYNC       = 20,
    FUSE_SETXATTR    = 21,
    FUSE_GETXATTR    = 22,
    FUSE_LISTXATTR   = 23,
    FUSE_REMOVEXATTR = 24,
    FUSE_FLUSH       = 25,
    FUSE_INIT        = 26,
    FUSE_OPENDIR     = 27,
    FUSE_READDIR     = 28,
    FUSE_RELEASEDIR  = 29,
    FUSE_FSYNCDIR    = 30,
    /* (GETLK 31, SETLK 32, SETLKW 33, ACCESS 34, CREATE 35, INTERRUPT 36,
       BMAP 37: not sent) */
    FUSE_DESTROY     = 38,              /* at umount, waited for: the server closes its filesystem */
    /* (IOCTL 39, POLL 40, NOTIFY_REPLY 41, BATCH_FORGET 42: not sent) */
    FUSE_FALLOCATE   = 43,
    /* (READDIRPLUS 44, RENAME2 45, LSEEK 46, COPY_FILE_RANGE 47, and on:
       not sent) */
};

struct fuse_entry_out {
    uint64_t nodeid;
    uint64_t generation;
    uint64_t entry_valid;
    uint64_t attr_valid;
    uint32_t entry_valid_nsec;
    uint32_t attr_valid_nsec;
    struct fuse_attr attr;
};

struct fuse_getattr_in {
    uint32_t getattr_flags;
    uint32_t dummy;
    uint64_t fh;
};

struct fuse_attr_out {
    uint64_t attr_valid;
    uint32_t attr_valid_nsec;
    uint32_t dummy;
    struct fuse_attr attr;
};

struct fuse_mknod_in {
    uint32_t mode;
    uint32_t rdev;
    uint32_t umask;
    uint32_t padding;
};

struct fuse_mkdir_in {
    uint32_t mode;
    uint32_t umask;
};

struct fuse_rename_in {
    uint64_t newdir;
};

struct fuse_link_in {
    uint64_t oldnodeid;
};

struct fuse_setattr_in {
    uint32_t valid;
    uint32_t padding;
    uint64_t fh;
    uint64_t size;
    uint64_t lock_owner;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t atimensec;
    uint32_t mtimensec;
    uint32_t ctimensec;
    uint32_t mode;
    uint32_t unused4;
    uint32_t uid;
    uint32_t gid;
    uint32_t unused5;
};

struct fuse_open_in {
    uint32_t flags;
    uint32_t open_flags;
};

struct fuse_open_out {
    uint64_t fh;
    uint32_t open_flags;
    int32_t backing_id;
};

struct fuse_release_in {
    uint64_t fh;
    uint32_t flags;
    uint32_t release_flags;
    uint64_t lock_owner;
};

struct fuse_flush_in {
    uint64_t fh;
    uint32_t unused;
    uint32_t padding;
    uint64_t lock_owner;
};

struct fuse_read_in {
    uint64_t fh;
    uint64_t offset;
    uint32_t size;
    uint32_t read_flags;
    uint64_t lock_owner;
    uint32_t flags;
    uint32_t padding;
};

struct fuse_write_in {
    uint64_t fh;
    uint64_t offset;
    uint32_t size;
    uint32_t write_flags;
    uint64_t lock_owner;
    uint32_t flags;
    uint32_t padding;
};

struct fuse_write_out {
    uint32_t size;
    uint32_t padding;
};

struct fuse_statfs_out {
    struct fuse_kstatfs st;
};

struct fuse_fsync_in {
    uint64_t fh;
    uint32_t fsync_flags;
    uint32_t padding;
};

#define FUSE_COMPAT_SETXATTR_IN_SIZE 8  /* what is sent: size and flags (no FUSE_SETXATTR_EXT) */

struct fuse_setxattr_in {
    uint32_t size;
    uint32_t flags;
    uint32_t setxattr_flags;
    uint32_t padding;
};

struct fuse_getxattr_in {
    uint32_t size;
    uint32_t padding;
};

struct fuse_getxattr_out {
    uint32_t size;
    uint32_t padding;
};

struct fuse_init_in {
    uint32_t major;
    uint32_t minor;
    uint32_t max_readahead;
    uint32_t flags;
    uint32_t flags2;
    uint32_t unused[11];
};

#define FUSE_COMPAT_22_INIT_OUT_SIZE 24 /* the least an answer to INIT may be */

struct fuse_init_out {
    uint32_t major;
    uint32_t minor;
    uint32_t max_readahead;
    uint32_t flags;
    uint16_t max_background;
    uint16_t congestion_threshold;
    uint32_t max_write;
    uint32_t time_gran;
    uint16_t max_pages;
    uint16_t map_alignment;
    uint32_t flags2;
    uint32_t max_stack_depth;
    uint16_t request_timeout;
    uint16_t unused[11];
};

struct fuse_fallocate_in {
    uint64_t fh;
    uint64_t offset;
    uint64_t length;
    uint32_t mode;
    uint32_t padding;
};

struct fuse_in_header {
    uint32_t len;
    uint32_t opcode;
    uint64_t unique;
    uint64_t nodeid;
    uint32_t uid;
    uint32_t gid;
    uint32_t pid;
    uint16_t total_extlen;
    uint16_t padding;
};

struct fuse_out_header {
    uint32_t len;
    int32_t error;
    uint64_t unique;
};

struct fuse_dirent {
    uint64_t ino;
    uint64_t off;
    uint32_t namelen;
    uint32_t type;
    char name[];
};

#define FUSE_NAME_OFFSET 24             /* offsetof(struct fuse_dirent, name) */
#define FUSE_DIRENT_ALIGN(x) (((x) + sizeof(uint64_t) - 1) & ~(sizeof(uint64_t) - 1))
#define FUSE_DIRENT_SIZE(d) FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + (d)->namelen)

#define FUSE_MIN_READ_BUFFER 8192       /* a server's read buffer is at least this */

#endif

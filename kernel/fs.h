/* Rainyday: files. One filesystem for now, a RAM filesystem (ramfs) filled
   from the initramfs at boot; open files; the console as a file. */
#ifndef RAINYDAY_FS_H
#define RAINYDAY_FS_H

#include "asm/layout.h"
#include <stdint.h>
#include <stddef.h>
#include "config.h"

#define S_IFMT   0170000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_IFCHR  0020000
#define S_IFLNK  0120000
#define S_IFSOCK 0140000
#define S_IFIFO  0010000
#define S_IFBLK  0060000

struct dentry;
struct inode;

/* a disk filesystem's operations (ext2.c); ramfs inodes have none */
struct fs_extent { uint64_t logical, physical, length; };  /* bytes: in the file, on its device */

struct fs_ops {
    /* make name in dir: a file, directory, node (rdev) or symlink (link) */
    int (*create)(struct inode *dir, const char *name, size_t len, uint32_t mode, uint32_t rdev,
                  const char *link, struct inode **out);
    int (*unlink)(struct inode *dir, const char *name, size_t len, int isdir);
    int (*link)(struct inode *dir, const char *name, size_t len, struct inode *ip);
    int (*rename)(struct inode *odir, const char *oname, size_t olen, struct inode *ndir,
                  const char *nname, size_t nlen);
    long (*read)(struct inode *ip, uint64_t off, void *buf, uint64_t n);
    int64_t (*seek_data)(struct inode *ip, uint64_t off, int hole);   /* lseek SEEK_DATA/SEEK_HOLE (0: none) */
    long (*write)(struct inode *ip, uint64_t off, const void *buf, uint64_t n);
    int (*truncate)(struct inode *ip, uint64_t size);
    /* free the blocks wholly inside [off, off + len) and zero the rest of
       it (within the file); zero_range: the extent-file only mode too */
    int (*punch)(struct inode *ip, uint64_t off, uint64_t len, int zero_range);
    /* extended attributes, by full name ("user.x"): get (size 0: its
       length; -ENODATA, -ERANGE), set (val 0: remove; flags XATTR_CREATE,
       XATTR_REPLACE), list (the names, NUL after each) */
    long (*getxattr)(struct inode *ip, const char *name, void *buf, size_t size);
    int (*setxattr)(struct inode *ip, const char *name, const void *val, size_t size, int flags);
    long (*listxattr)(struct inode *ip, char *buf, size_t size);
    void (*changed)(struct inode *ip);  /* mode or times changed: write it back */
    void (*released)(struct inode *ip); /* the last open file closed */
    int (*opened)(struct inode *ip, int write); /* open(2) of a regular file (fuse: the server opens it then) */
    void (*refresh)(struct inode *ip);  /* stat: the attributes brought up to date (fuse: from the server) */
    void (*accessed)(struct inode *ip, int strict); /* read: the atime (relatime), kept on the disk */
    int (*fsync)(struct inode *ip, int datasync); /* fsync(2), after the writeback (fuse: FSYNC to the server) */
    /* the frame holding page index of the file (cached; 0 past the end) */
    int (*getpage)(struct inode *ip, uint64_t index, uint64_t *pa);
    /* write the cached pages back (shared writable mappings change them) */
    int (*writeback)(struct inode *ip);
    /* write one cached page back (bdflush: a page a shared mapping wrote) */
    int (*writepage)(struct inode *ip, uint64_t index);
    /* the inode whose cached pages these are, where they can be written (an
       overlay's upper file; 0: its own): a mapping's write is marked there,
       so reclaim on that filesystem sees it */
    struct inode *(*backing)(struct inode *ip);
    /* FS_IOC_FIEMAP, FIBMAP: the file's extents from byte start (at most
       max, in order; written back first), how many; *last: the file has
       none after them (0: none mapped / no such op: EOPNOTSUPP) */
    long (*fiemap)(struct inode *ip, uint64_t start, uint64_t len, struct fs_extent *out, uint32_t max,
                   int *last);
    int tmpfile;                /* O_TMPFILE can be made here (else EOPNOTSUPP) */
    /* FITRIM (fstrim, 0222): the filesystem's free blocks in bytes
       [start, start + len), in free runs of at least minlen bytes, told to
       its disk; the bytes told (or -EOPNOTSUPP, -EROFS ...) */
    long (*trim)(struct inode *ip, uint64_t start, uint64_t len, uint64_t minlen);
    /* EXT4_IOC_RESIZE_FS: grow the filesystem to blocks (of its own size) */
    long (*resize)(struct inode *ip, uint64_t blocks);
};

#define MAGIC_TEXT 1
struct path;
struct proc;
struct file;

struct inode {
    uint64_t ino;
    uint32_t mode;              /* type and permission bits, as in st_mode */
    uint32_t uid, gid;          /* owner */
    uint32_t nlink;
    uint64_t size;
    uint64_t mtime;             /* seconds (two's complement: before 1970 too) */
    uint64_t atime, ctime;
    uint32_t atime_ns, mtime_ns, ctime_ns;
    /* regular file: data in whole pages (physical frames), grown on write;
       on a disk filesystem, the pages read so far (the page cache) */
    uint64_t *pages;
    uint64_t npages, cap;
    uint64_t nshmem;            /* a RAM file's: how many of them are counted in fs_shmem */
    /* pages a shared writable mapping wrote since bdflush last wrote them
       (a bit each; mdirty_all: the table could not grow, all of them) */
    uint8_t *mdirty;
    uint64_t mdirty_n;
    uint8_t mdirty_any, mdirty_all;
    uint8_t rom;                /* its pages are read-only memory (an initramfs left in
                                   flash): copied to RAM before anything changes them */
    /* directory: its entries; parent for ".." */
    struct dentry *children;
    struct inode *parent;
    char *link;                 /* symlink target */
    struct pipe *fifo;          /* a named pipe while it is open */
    uint32_t rdev;              /* device node: (major << 8) | minor */
    /* a generated file (procfs): its contents, or a symlink's target, come
       from gen(ip, buf, size) at read time; arg says whose (a pid) */
    long (*gen)(struct inode *ip, char *buf, size_t n);
    int arg;
    /* a file that is a window on something (/proc/<pid>/mem): reads and
       writes at an offset go here */
    long (*rw)(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write);
    int hidden;                 /* there by name, not in its directory's listing (/proc/<tid>) */
    void *priv;                 /* what a kernel-made file is (a message queue) */
    struct autofs_sb *autofs;   /* an autofs root (fs/autofs.c) */
    void (*gone)(struct inode *ip);     /* its last link and last open gone */
    /* a generated directory: entries come from these, not from children */
    int (*dyn_lookup)(struct inode *dir, const char *name, size_t len, struct inode **out);
    int (*dyn_list)(struct inode *dir, uint64_t index, char *name, size_t n, uint64_t *ino,
                    uint32_t *mode);    /* 0: an entry, -1: no more */
    /* the same, by a place that stays good when entries go between two
       reads (rm -r): the entry at *pos or the first after it, and *pos
       where to go on (0: the start; any value may come from an lseek).
       1: an entry, 0: no more, or an error */
    int (*dyn_next)(struct file *f, uint64_t *pos, char *name, size_t n, uint64_t *ino, uint32_t *mode);
    uint32_t (*dyn_nlink)(struct inode *ip);   /* its link count now (procfs's task/: 2 + threads), or 0 */
    struct inode *dparent;      /* the directory of its last link (to name its path); a RAM one: by fs_named */
    int kids;                   /* a RAM directory: the inodes whose dparent it is */
    struct inode *dead_next;    /* on the list of the dead still in use (inode_reclaim) */
    uint8_t dead;
    /* a disk filesystem's inode */
    struct fs_ops *ops;
    void *sb;                   /* its filesystem (0: ramfs) */
    void *fsdata;
    char *dname;                /* the name it was last found under */
    uint64_t blocks;            /* 512-byte units, for stat */
    uint32_t dev;               /* st_dev */
    int opens;                  /* open files */
    int writers;                /* of them, open for writing (a regular file) */
    int pins;                   /* pointed at by calls that may sleep: not freed until they let go (inode_reclaim) */
    int execs;                  /* address spaces running it: no writing (ETXTBSY) */
    struct xattr *xattrs;       /* a RAM file's extended attributes (fs/xattr.c) */
    int nosec;                  /* known to carry no security.capability */
    struct pacl *acl[2];        /* its POSIX ACLs, access and default, once read (fs/acl.c) */
    uint8_t acl_known;          /* which of them were read (bit 1 << type) */
    /* a /proc magic link (/proc/<pid>/ns/uts): followed, it is this
       inode, not the path its text says */
    int (*magic)(struct inode *link, struct path *to);  /* 0: *to; MAGIC_TEXT: its text; < 0: an error */
    int mountpoint;             /* mounts on it (fs/mount.c), in any namespace */
    int heap;                   /* a block of its own (ramfs, ext2), freed when nothing reaches it */
    uint8_t memfd;              /* made by memfd_create: it can carry seals */
    uint8_t tmpfile;            /* made by O_TMPFILE, no name yet: linkat may give it one */
    uint8_t pinned;             /* its pages are another process's, pinned (a DRM userptr,
                                   dev/dribuf.c): its size fixed, unpinned when freed */
    uint32_t seals;             /* F_SEAL_*: what may no longer be done to it */
    struct cgroup *cg;          /* a cgroup's directory (cgroup.c) */
    /* a /proc file whose change can be waited for (poll: POLLPRI | POLLERR,
       as Linux's /proc/sys and mountinfo): the count of changes */
    const uint64_t *changes;
    uint8_t psi_res;            /* /proc/pressure/X: X + 1 (triggers, psi.c) */
};

#define F_SEAL_SEAL         0x01        /* no more seals */
#define F_SEAL_SHRINK       0x02
#define F_SEAL_GROW         0x04
#define F_SEAL_WRITE        0x08
#define F_SEAL_FUTURE_WRITE 0x10        /* no new writes; mappings made before go on */
#define F_SEAL_EXEC         0x20        /* its mode's x bits stay as they are */

struct dentry {
    char *name;
    struct inode *inode;
    struct dentry *next;
    unsigned long cookie;       /* its place for getdents (dentry_cookie): lists are newest first */
};
unsigned long dentry_cookie(void);      /* for an entry put at the head of a directory's children (fs/ramfs.c) */

#define FILE_INODE   1             /* a ramfs regular file or directory */
#define FILE_CONSOLE 2             /* the terminal (tty.c) */
#define FILE_PIPE    3             /* one end of a pipe (pipe.c) */
#define FILE_NULL    4             /* /dev/null */
#define FILE_ZERO    5             /* /dev/zero */
#define FILE_RANDOM  6             /* /dev/urandom, /dev/random */
#define FILE_SOCKET  7             /* net/socket.c */
#define FILE_PTM     8             /* a pty master (/dev/ptmx); FILE_CONSOLE is any tty */
#define FILE_BLOCK   9             /* the disk, /dev/vda (dev/blkdev.c) */
#define FILE_RTC     10            /* the hardware clock, /dev/rtc0 (dev/rtc.c) */
#define FILE_EVENTFD 11            /* the event files (fs/event.c) */
#define FILE_TIMERFD 12
#define FILE_SIGNALFD 13
#define FILE_EPOLL   14
#define FILE_INOTIFY 15
#define FILE_PIDFD   16
#define FILE_MQUEUE  17
#define FILE_LOOPCTL 18            /* /dev/loop-control (dev/loop.c) */
#define FILE_FSCTX   19            /* a filesystem context: fsopen, fspick (fs/mount.c) */
#define FILE_FB      20            /* /dev/fb0 (dev/fb.c) */
#define FILE_EVDEV   21            /* /dev/input/eventN (dev/input.c) */
#define FILE_UINPUT  22            /* /dev/uinput (dev/uinput.c) */
#define FILE_VFIO_CONT  23         /* /dev/vfio/vfio (dev/vfio.c) */
#define FILE_VFIO_GROUP 24         /* /dev/vfio/noiommu-N */
#define FILE_VFIO_DEV   25         /* a device handed to a process */
#define FILE_TUN     26            /* /dev/net/tun (net/tun.c) */
#define FILE_MOUSEDEV 27           /* /dev/input/mice, mouseN, /dev/psaux (dev/input.c) */
#define FILE_DRI     28            /* /dev/dri/cardN, renderD(128+N): a client (dev/dri.c) */
#define FILE_DRIHOST 29            /* /dev/dri-host: the process serving one */
#define FILE_FENCE   30            /* a sync_file (dev/dribuf.c) */
#define FILE_DMABUF  31            /* a dma-buf (dev/dribuf.c) */
#define FILE_FUSE    32            /* /dev/fuse: a filesystem's server (fs/fuse.c) */
#define FILE_SECCOMP 33            /* a seccomp filter's listener (seccomp.c) */
#define FILE_LANDLOCK 34           /* a Landlock ruleset (landlock.c) */
#define FILE_AUTOFS  35            /* /dev/autofs (fs/autofs.c) */
#define FILE_KMSG    36            /* /dev/kmsg: the kernel log by records (kprintf.c); off and
                                      seen: the reader's place and record number */
#define FILE_USBFS   37            /* /dev/bus/usb/BBB/DDD: a program's (dev/usbfs.c) */
#define FILE_USBHOST 38            /* /dev/usb-host: the process serving them (rumpusb) */
#define FILE_RULSW   39            /* /dev/rulsw: NOT, the server of NT processes' calls (rulsw.c) */
#define FILE_NTSYNC  40            /* /dev/ntsync: a device of NT's waitable objects (ntsync.c, ticket 0085) */
#define FILE_NTSYNC_OBJ 41         /* one of its objects: a semaphore, mutex or event */
#define FILE_KVM     42            /* /dev/kvm (arch/x86_64/kvm.c, ticket 0166) */
#define FILE_KVM_VM  43            /* one of its VMs */
#define FILE_KVM_VCPU 44           /* a VM's vCPU */
#define FILE_BPF     45            /* a BPF program or map (bpfdev.c, ticket 0206) */
#define FILE_VFIO_PLAT 46           /* a device of the chip handed to a process (dev/vfio_platform.c) */
#define FILE_IS_EVENT(k) ((k) >= FILE_EVENTFD && (k) <= FILE_MQUEUE)

struct pipe;
struct socket;
struct tty;

/* a place in the tree: an inode, and the mount it is seen through (one
   directory can be seen through several: bind mounts, namespaces) */
struct mount;
struct path {
    struct mount *mnt;          /* 0: whichever mount shows the inode (the kernel's own lookups) */
    struct inode *ip;
};

struct file {
    int kind;
    int refs;
    int flags;                  /* open(2) flags */
    uint64_t off;
    struct inode *inode;        /* also for device nodes, for fstat */
    struct mount *mnt;          /* the mount it was opened through (0: not by a path) */
    struct pipe *pipe;
    int pipe_write;             /* which end */
    uint64_t fifo_waited;       /* a FIFO opened to read before any writer: see pipe_poll */
    struct socket *sock;
    struct tty *tty;            /* FILE_CONSOLE, FILE_PTM */
    void *priv;                 /* the event files' state */
    struct inode *held;         /* a device's or FIFO's inode, held while it is open (FILE_INODE: inode) */
    struct mm *mm;              /* /proc/<pid>/mem: the memory it was opened on (held) */
    int pagemap;                /* /proc/<pid>/pagemap: 1 opened, 2 with frame numbers (CAP_SYS_ADMIN at the open) */
    uint8_t ll_notrunc;         /* opened where Landlock denies truncate: ftruncate is EACCES */
    uint8_t ll_noioctl;         /* a device opened where Landlock denies IOCTL_DEV: ioctl is EACCES */
    int watched;                /* epoll entries that name it (they go with its last close) */
    uint64_t seen;              /* inode->changes: the count it has told of */
    uint32_t rblocked, wblocked;    /* reads and writes it said EAGAIN to: where an
                                       edge-triggered epoll may tell again (fs/event.c) */
    char *gen;                  /* (a FUSE directory: its listing, read at the start)
                                   a generated file's text, made at a read from 0 and served
                                   to the reads after it (as Linux's seq_file: a reader in
                                   pieces sees one whole text; ticket 0151) */
    uint64_t gen_len;
    int owner;                  /* F_SETOWN: a pid, or minus a process group (SIGIO's, for a socket) */
    int sigio;                  /* F_SETSIG: the signal sent in SIGIO's place (0: SIGIO) */
    uint8_t leased;             /* F_SETLEASE gave it a lease (fs/lock.c) */
    struct psi_trig *psi_trig;  /* a pressure file's trigger (psi.c) */
};

/* device numbers */
/* a device number as Linux's 32-bit dev_t to user space (new_encode_dev):
   minor's low 8 bits, major 12 bits, minor's high 12; for minors under
   256 just (major << 8) | minor, so a comparison with a kernel device's
   DEV() holds as it did. Bigger minors (mknod's: udev's tests) keep their
   high bits, above the major, and never look like a smaller device. */
#define DEV(major, minor) ((((minor) & 0xFFu) | (((major) & 0xFFFu) << 8) | (((minor) & 0xFFF00u) << 12)))
#define DEV_MAJOR(d) (((d) >> 8) & 0xFFFu)
#define DEV_MINOR(d) (((d) & 0xFFu) | (((d) >> 12) & 0xFFF00u))
#define DEV_NULL    DEV(1, 3)
#define DEV_ZERO    DEV(1, 5)
#define DEV_FULL    DEV(1, 7)              /* /dev/full: /dev/zero's reads, writes ENOSPC */
#define DEV_RANDOM  DEV(1, 8)
#define DEV_KMSG    DEV(1, 11)
#define DEV_URANDOM DEV(1, 9)
#define DEV_TTY     DEV(5, 0)
#define DEV_CONSOLE DEV(5, 1)
#define DEV_TTYS0   DEV(4, 64)         /* ttyS0..3: 64..67, whichever console each is on */
#define DEV_TTY1    DEV(4, 1)          /* tty1..N: the consoles; tty0: the one the screen shows */
#define DEV_PTMX    DEV(5, 2)
#define DEV_VDA     DEV(254, 0)
#define DEV_RTC     DEV(252, 0)
#define DEV_FB0     DEV(29, 0)
#define DEV_UINPUT  DEV(10, 223)
#define DEV_PSAUX   DEV(10, 1)
#define DEV_TUN     DEV(10, 200)
#define DEV_VFIO    DEV(10, 196)
#define DEV_FUSE    DEV(10, 229)
#define DEV_AUTOFS  DEV(10, 235)
#define DEV_DRIHOST DEV(10, 250)        /* (Rainyday's own: a misc minor Linux leaves free) */
#define DEV_RULSW   DEV(10, 249)        /* /dev/rulsw: NOT (rulsw.c; Rainyday's own) */
#define DEV_NTSYNC  DEV(10, 248)        /* /dev/ntsync (ntsync.c; Linux's is a dynamic misc minor) */
#define DEV_KVM     DEV(10, 232)        /* /dev/kvm (arch/x86_64/kvm.c; Linux's number) */
#define DEV_TTYHOST DEV(10, 247)        /* /dev/tty-host: a pty a userland driver serves as a device tty (tty.c; Rainyday's own) */
#define DEV_USBHOST DEV(10, 251)        /* /dev/usb-host: the process serving usbfs (dev/usbfs.c; Rainyday's own) */
#define VFIO_GROUP_MAJOR 241       /* /dev/vfio/noiommu-N: minor N */
#define INPUT_MAJOR 13             /* /dev/input/eventN: minor 64 + N; mouseN 32 + N; mice 63 */
#define PTS_MAJOR   136

/* ramfs */
void fs_init(void);
struct path fs_ipath(struct inode *ip);         /* {0, ip}: the mount found when needed */
struct path fs_root_path(void);                 /* "/" for the current process */
struct inode *fs_root(void);                    /* its inode */
struct inode *fs_rootfs(void);                  /* the RAM filesystem the kernel started on */
struct inode *fs_instance(void);                /* a new RAM filesystem's root */
struct inode *fs_anon_file(uint32_t perm, const char *name);    /* memfd_create */
int fs_is_ancestor(struct inode *a, struct inode *b);   /* directory a is b or above it, in one filesystem */
int fs_path_under(struct path p, struct path top);     /* p is top or below it, mounts crossed */
int fs_lookup(struct path cwd, const char *path, struct inode **out);
int fs_lookup_path(struct path cwd, const char *path, struct path *out);
int fs_lookup_parent(struct path cwd, const char *path, struct inode **dir);
int fs_lookup_path_nofollow(struct path cwd, const char *path, struct path *out);
int fs_create(struct path cwd, const char *path, uint32_t mode, struct inode **out);
int fs_unlink(struct path cwd, const char *path);
struct inode *fs_kernel_file(struct inode *dir, const char *name, uint32_t mode);  /* a RAM directory's own file, made by the kernel */
void fs_inode_free(struct inode *ip);   /* an inode nothing reaches: freed */
void inode_reclaim(struct inode *ip);   /* freed if nothing names or holds it */
void fs_named(struct inode *ip, struct inode *dir);     /* dir is now the directory of its name */
void fs_tree_free(struct inode *top);   /* a RAM filesystem no longer mounted: all of it, but what is held */
void inode_sweep(void);
void fs_sweep(void);                    /* removed directories, unmounted mounts: those no longer used freed */
void mount_hold(struct mount *m);       /* a file's, a program's: m (or 0) stays while held */
void mount_drop(struct mount *m);
int fs_symlink(struct path cwd, const char *path, const char *target);
long fs_gen(struct inode *ip, char **out);    /* a generated file's text (kmalloc'd), its length */
long fs_read(struct inode *ip, uint64_t off, void *buf, uint64_t n);
long fs_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n);
#define XATTR_CREATE    1
#define XATTR_REPLACE   2
#define XATTR_NAME_MAX  255
#define XATTR_SIZE_MAX  65536
#define XATTR_LIST_MAX  65536
struct xattr;
int xattr_ns(const char *name);
long xattr_get(struct inode *ip, const char *name, void *buf, size_t size);
int xattr_set(struct inode *ip, const char *name, const void *val, size_t size, int flags);
long xattr_list(struct inode *ip, char *buf, size_t size);
int xattr_anon(const char *name, int write);    /* a pipe's or socket's answer */
void xattr_drop(struct inode *ip);              /* a RAM inode's, all of them (it is freed) */
long xattr_get_kernel(struct inode *ip, const char *name, void *buf, size_t size);  /* unchecked */
void file_kill_privs(struct inode *ip, int chown);  /* written, truncated, chowned */
long xattr_list_kernel(struct inode *ip, char *buf, size_t size);   /* unchecked */
/* a layer's entries, by inode, unchecked (fs/ramfs.c, for fs/overlay.c) */
int fs_ll_lookup(struct inode *dir, const char *name, size_t len, struct inode **out);
int fs_ll_create(struct inode *dir, const char *name, size_t len, uint32_t mode, uint32_t rdev, const char *link,
                 struct inode **out);
int fs_ll_unlink(struct inode *dir, const char *name, size_t len, int isdir);
int fs_ll_link(struct inode *dir, const char *name, size_t len, struct inode *ip);
int fs_ll_rename(struct inode *odir, const char *oname, size_t olen, struct inode *ndir, const char *nname, size_t nlen);
int fs_ll_next(struct inode *dir, uint64_t *pos, char *name, size_t n, uint64_t *ino, uint32_t *mode);
int mount_keeps_xattrs(struct inode *ip);    /* a RAM filesystem that keeps them (tmpfs) */
int xattr_store(struct inode *ip, const char *name, const void *val, size_t size);  /* unchecked; val 0 removes */

/* fs/acl.c: POSIX ACLs */
#define ACL_ACCESS    0
#define ACL_DEFAULT   1
#define ACL_USER_OBJ  0x01
#define ACL_USER      0x02
#define ACL_GROUP_OBJ 0x04
#define ACL_GROUP     0x08
#define ACL_MASK      0x10
#define ACL_OTHER     0x20
#define S_UMASK       0x40000000u   /* in a new file's mode: apply the umask (unless a default ACL) */
struct pacl_entry {
    uint16_t tag, perm;
    uint32_t id;
};
struct pacl {
    int n;
    struct pacl_entry e[];
};
int acl_type(const char *name);         /* ACL_ACCESS, ACL_DEFAULT, -1 */
int acl_permission(struct inode *ip, int mask);     /* -EAGAIN: none, the mode decides */
uint32_t acl_new_mode(struct inode *dir, uint32_t mode);
void acl_inherit(struct inode *dir, struct inode *ip);
void acl_chmod(struct inode *ip);
long acl_xattr_get(struct inode *ip, int type, void *buf, size_t size);
int acl_xattr_set(struct inode *ip, int type, const void *val, size_t size);
int fs_punch(struct inode *ip, uint64_t off, uint64_t len, int zero_range);   /* -EOPNOTSUPP */
uint64_t fs_resident(struct inode *ip);  /* a RAM file's pages that exist */
int fs_truncate(struct inode *ip, uint64_t size);
int fs_path(struct path dir, char *buf, size_t n);     /* the absolute path of a directory */
int fs_removed(struct path p);          /* a directory with no name left */
int fs_inner_path(struct inode *ip, char *buf, size_t n);  /* its path in its own filesystem */
int fs_name(struct mount *m, struct inode *ip, char *buf, size_t n);  /* any inode's path, if it has one */
int fs_lookup_nofollow(struct path cwd, const char *path, struct inode **out);
int fs_rmdir(struct path cwd, const char *path);
int fs_link(struct path odir, const char *oldpath, struct path ndir, const char *newpath);
int fs_link_path(struct path old, struct path ndir, const char *newpath);
int fs_rename(struct path odir, const char *oldpath, struct path ndir, const char *newpath);
int fs_exchange(struct path odir, const char *oldpath, struct path ndir, const char *newpath);
int fs_mknod(struct path cwd, const char *path, uint32_t mode, uint32_t rdev);
void fs_changed(struct inode *ip);              /* after a change to mode or times */
int fs_ensure_pages(struct inode *ip, uint64_t npages);    /* room in ip->pages */
int fs_rom_pages(struct inode *ip, uint64_t pa, uint64_t size);   /* contents in read-only memory, copied on change */
int fs_adopt_pages(struct inode *ip, const void *data, uint64_t size);   /* a boot module's pages its own (page-aligned data) */
/* a file page's frame (0: a hole); create: give a RAM file's hole a page */
int fs_page(struct inode *ip, uint64_t index, uint64_t *pa, int create);
int fs_writeback(struct inode *ip);
struct inode *fs_backing(struct inode *ip);     /* the inode under ip that has its pages (0: itself) */
void fs_page_dirtied(struct inode *ip, uint64_t index);        /* (a shared mapping's write fault) */
int fs_page_mdirty(const struct inode *ip, uint64_t index);   /* written through a mapping, not yet to the disk:
                                                                  never to be dropped from the cache (reclaim) */
struct inode *fs_mdirty_take(void);     /* bdflush's: a file with such pages (held; 0: none) */
int fs_mdirty_files(void);              /* how many such files now */
int fs_writepage(struct inode *ip, uint64_t index);             /* mapped changes to the disk */
/* fs/mount.c: crossing mounts */
struct mount *mount_on(struct mount *m, struct inode *ip);     /* the top one mounted at (m, ip) */
struct path mount_down(struct path p);          /* through what is mounted there */
int mount_up(struct path *p);                   /* a mount's root: to its mount point; 0: none */
struct mount *mount_dev(void);                   /* devtmpfs's own mount (where the kernel's /dev nodes are) */
struct mount *mount_find(struct inode *ip);     /* a mount that shows ip */
struct path mount_ns_root(void);                /* the namespace's "/" */
int mount_id_of(struct path p, int *is_root);   /* its mount's id; whether p is that mount's root */
struct inode *mount_root_inode(struct mount *m);   /* what it shows (0 for none) */
int mount_shows(struct inode *root);            /* root is mounted somewhere */
/* a mount's flags: the ST_ bits statfs reports */
#define MNT_RDONLY     1
#define MNT_NOSUID     2
#define MNT_NODEV      4
#define MNT_NOEXEC     8
#define MNT_NOATIME    1024
#define MNT_NODIRATIME 2048
#define MNT_RELATIME   4096
#define MNT_NOSYMFOLLOW 0x2000
int mount_flags(struct mount *m);               /* m 0: none */
int mount_writable(struct path p);              /* 0, or -EROFS */

/* mount.c */
long sys_mount(unsigned long src, unsigned long target, unsigned long type, uint64_t flags, unsigned long data);
long sys_umount(unsigned long target, int flags);
long sys_sync(void);
long sys_chroot(unsigned long path);
long sys_pivot_root(unsigned long unew, unsigned long uold);
void mount_init(void);
int mount_root(const char *src, int ro);
struct inode *mount_devroot(void);
struct inode *mount_ptsroot(void);
struct inode *mount_procroot(void);
/* one of /proc's magic links (fd/N, exe, cwd, root, ns/...), which lead to a place, not by a path: openat2's
   RESOLVE_NO_MAGICLINKS. /proc/self, thread-self and mounts are ordinary ones, their text made when read */
static inline int magic_link(const struct inode *ip)
{
    return ip->magic || (ip->gen && ip->dparent != mount_procroot());
}
struct inode *mount_sysroot(void);
struct netdev;
#ifdef CONFIG_SYSFS
void sysfs_init(void);
void sysfs_net_add(struct netdev *d);       /* an interface made later (a TUN or TAP) */
void sysfs_net_remove(struct netdev *d);
void sysfs_net_rename(struct netdev *d, const char *old, const char *name);   /* (sets d->name) */
void sysfs_drm_add(uint32_t minor, const char *slot);      /* dev/dri.c: cardN or renderD(128+N); slot: its PCI function, or 0 */
void sysfs_drm_remove(uint32_t minor, const char *slot);
void sysfs_drm_change(uint32_t minor, const char *slot);   /* a display plugged or unplugged: the uevent */
/* dev/dri.c: sound card N (DRIHOST_KIND_SOUND) or videoN came; under USB
   device usbidx's interface ifno (usb: its name, "1-1", and configuration),
   or (usb 0) devices/virtual */
struct sysfs_usbif { int idx, ifno, config; char name[24]; };
void sysfs_class_add(int kind, int n, const struct sysfs_usbif *usb);
void sysfs_class_remove(int kind, int n, const struct sysfs_usbif *usb);
void sysfs_input_add(int num);                   /* dev/input.c: inputN and its eventN came */
void sysfs_input_remove(int num);
void sysfs_pci_add(int i);                       /* hotplug: the PCI function at place i (pci_nth) came */
void sysfs_pci_remove(int i);                    /* or is going */
struct blkdev;
void sysfs_block_add(struct blkdev *d);          /* dev/blk.c: a partition (or disk) made after boot: its entries, "add" */
void sysfs_block_remove(struct blkdev *d);       /* going: "remove", its entries */
void sysfs_block_change(struct blkdev *d);       /* a "change" event (a partition resized) */
#else
/* no /sys: a sysfs mount is an empty directory */
static inline void sysfs_init(void) {}
static inline void sysfs_input_add(int num) { (void)num; }
struct sysfs_usbif { int idx, ifno, config; char name[24]; };
static inline void sysfs_class_add(int kind, int n, const struct sysfs_usbif *usb) { (void)kind; (void)n; (void)usb; }
static inline void sysfs_class_remove(int kind, int n, const struct sysfs_usbif *usb) { (void)kind; (void)n; (void)usb; }
static inline void sysfs_input_remove(int num) { (void)num; }
static inline void sysfs_net_add(struct netdev *d) { (void)d; }
static inline void sysfs_net_remove(struct netdev *d) { (void)d; }
#define sysfs_net_rename(d, old, nm) ((void)(old), memcpy((d)->name, (nm), sizeof (d)->name))
static inline void sysfs_drm_add(uint32_t minor, const char *slot) { (void)minor; (void)slot; }
static inline void sysfs_drm_remove(uint32_t minor, const char *slot) { (void)minor; (void)slot; }
static inline void sysfs_drm_change(uint32_t minor, const char *slot) { (void)minor; (void)slot; }
static inline void sysfs_pci_add(int i) { (void)i; }
static inline void sysfs_pci_remove(int i) { (void)i; }
struct blkdev;
static inline void sysfs_block_add(struct blkdev *d) { (void)d; }
static inline void sysfs_block_remove(struct blkdev *d) { (void)d; }
static inline void sysfs_block_change(struct blkdev *d) { (void)d; }
#endif
void mount_shutdown(void);
int mount_describe(struct proc *p, char *buf, size_t n);  /* p's namespace's (0: the caller's) */
int mount_covers(struct inode *ip);                 /* something is mounted on it, in the caller's namespace */
int mount_statfs(struct path p, void *out);     /* 1: filled in (a mounted filesystem) */
int mount_describe_info(struct proc *p, char *buf, size_t n);   /* /proc/PID/mountinfo */

/* initramfs: a cpio archive in the newc format */
int initramfs_load(const void *archive, uint64_t size);

/* open files */
int file_writes(struct file *f);
struct file *file_open_inode(struct inode *ip, int flags);   /* also device nodes; NULL + *err */
struct file *file_open_dev(struct inode *ip, int flags, int *err);
struct file *file_console(void);
void file_console_node(struct inode *ip);       /* /dev/console's node, for the console file */
struct file *file_dup(struct file *f);
struct file *file_hold_inode(struct file *f, struct inode *ip);
void eventfd_signal(struct file *f);       /* fs/event.c: an eventfd, one more */
int eventfd_hook(struct file *f, void (*fn)(void *arg), void *arg);   /* a kernel user told of each signal (0: none); -EBUSY: taken */
uint64_t eventfd_take(struct file *f);     /* its count, now 0 */
void file_close(struct file *f);
#define O_PATH 010000000                        /* a descriptor that only names a place */
struct file *file_open_path(struct inode *ip, int flags);   /* an O_PATH one */
struct file *file_new(int kind, int flags);
extern uint64_t uts_changes, mount_changes, vt_changes, swap_changes;   /* (and the screen's console) */    /* hostname/domainname; the mount table */
void changed(uint64_t *count);                  /* one more, and pollers told */
void mount_ctx_close(void *ctx);
void mount_anon_close(void *m);
int mount_is_top(struct path p);
int path_at(long dirfd, uint64_t path, int at_flags, struct path *p);   /* (syscall.c) */
const char *procfs_lookup_name(struct inode *dir, const char *name, size_t *len, char *buf, size_t n);
const char *procfs_list_name(struct inode *dir, const char *name, char *buf, size_t n);                /* the root of a tree that is on nothing */
long sys_fsopen(unsigned long name, unsigned flags);
long sys_fsconfig(long fd, unsigned cmd, unsigned long key, unsigned long value, int aux);
long sys_fsmount(long fd, unsigned flags, unsigned attr);
long sys_fspick(long dfd, uint64_t path, unsigned flags);
long sys_open_tree(long dfd, uint64_t path, unsigned flags);
long sys_move_mount(long fdfd, uint64_t fpath, long tdfd, uint64_t tpath, unsigned flags);
long sys_mount_setattr(long dfd, uint64_t path, unsigned flags, unsigned long uattr, uint64_t size);
long sys_statmount(uint64_t req, uint64_t buf, uint64_t bufsize, unsigned flags);
long sys_listmount(uint64_t req, uint64_t ids, uint64_t nr, unsigned flags);
void inode_hold(struct inode *ip);              /* an open file or a mapping uses it */
void inode_drop(struct inode *ip);              /* the last one gone: an unlinked file goes */

/* descriptors of the current process (syscall.c) */
struct file *fd_get(long fd);              /* 0: none, or O_PATH; held until the syscall returns */
struct file *fd_get_raw(long fd);          /* O_PATH ones too */
struct file *fd_peek(long fd);             /* not held: only for a look that does not sleep */
struct proc;
void fd_release_held(struct proc *p);      /* the syscall's end: its files' references dropped */
void file_put(struct file *f);             /* a reference dropped (file_close: also a close's POSIX locks) */
int fd_install(struct file *f, int lowest, int cloexec);
struct proc;
int fd_install_in(struct proc *p, struct file *f, int cloexec);   /* another process's table (dev/dri.c) */

/* pipes (pipe.c) */
int pipe_create(struct file **rd, struct file **wr);
void pipe_finish(struct pipe *pp, int (*stop)(void));   /* a writer done: until its readers are gone, or stop() */
long file_kwrite(struct file *f, const void *buf, uint64_t n, uint64_t *off);   /* from kernel memory */
struct file *file_create_core(const char *path);        /* a core file, made or emptied; 0: none (syscall.c) */
long sysctl_int(int *v, uint64_t off, void *buf, uint64_t n, int write);        /* a sysctl that is a number (procfs.c) */
/* whose a pipe or socket with no name is, and its mode (fchown, fchmod, fstat, /proc/PID/fd/N followed) */
struct anon_own { uint32_t uid, gid, mode; };
void anon_own_init(struct anon_own *o, uint32_t mode);     /* the current process's */
struct anon_own *pipe_own(struct pipe *pp);
struct anon_own *file_own(struct file *f);      /* 0: it has an inode, or is neither */
uint64_t pipe_id(struct pipe *pp);              /* its number (pipe:[id]) */
uint64_t anon_ino_next(void);
struct blkdev;
int ext2_on_disk(struct blkdev *disk, struct blkdev *d);   /* one mounted from another device of disk */
struct memcg;
uint64_t ext2_reclaim(uint64_t want, struct memcg *of);  /* out of memory: clean cached pages given back (of: a cgroup's alone) */
extern uint64_t ext2_cached;                    /* pages in ext2's page cache */
extern uint64_t fs_shmem;                       /* pages RAM files hold: tmpfs, memfd, shared memory (/proc/meminfo's Shmem) */
long pipe_read(struct pipe *pp, char *buf, uint64_t n, int nonblock);
long pipe_write(struct pipe *pp, const char *buf, uint64_t n, int nonblock);
void pipe_close(struct pipe *pp, int write_end);
int pipe_poll(struct pipe *pp, int write_end, uint64_t waited);  /* POLL* bits */
long pipe_wait_data(struct pipe *pp, int nonblock);
long pipe_wait_room(struct pipe *pp, int nonblock);
long pipe_size(struct pipe *pp, int set, uint64_t want);  /* F_GETPIPE_SZ, F_SETPIPE_SZ */
int procfs_dir_pid(struct inode *ip);
long ipc_proc(int which, char *buf, size_t n);     /* ipc.c: /proc/sysvipc/shm, msg, sem */
long ipc_sysctl(int which, char *buf, size_t n);
long ipc_sysctl_rw(int which, uint64_t off, void *buf, uint64_t n, int write);   /* ipc.c: /proc/sys/kernel/shm*, msg*, sem */
uint64_t pipe_fill(struct pipe *pp);
long pipe_user_pages(int hard, long set);    /* /proc/sys/fs/pipe-user-pages-soft (0), -hard (1): set (>= 0) or read */
long pipe_max_size(long set);               /* /proc/sys/fs/pipe-max-size: set (>= 0) or read (-1) */
void pipe_async(struct pipe *pp, int end, int owner, int sig);  /* O_ASYNC on an end: who is told, by what */
uint64_t pipe_peek(struct pipe *pp, char *buf, uint64_t n);
long pipe_tee(struct pipe *in, struct pipe *out, uint64_t len, int nonblock);
struct file *fifo_open(struct inode *ip, int flags, int *err);


#define O_NONBLOCK 04000           /* open(2), fcntl(2) */

#define POLLIN   0x001
#define POLLPRI  0x002
#define POLLOUT  0x004
#define POLLERR  0x008
#define POLLHUP  0x010
#define POLLNVAL 0x020

extern int poll_chan;
int file_poll(struct file *f);                  /* POLL* bits (syscall.c) */

/* event files: eventfd, timerfd, signalfd, epoll (event.c) */
/* packed on x86-64 only (Linux's EPOLL_PACKED); elsewhere data is aligned as
   it is there: to 8, but on i386 to 4 */
struct epoll_event_k {
    uint32_t events;
#ifdef ARCH_EPOLL_PADDED
    uint32_t pad;
#endif
    uint64_t data;
} __attribute__((packed));
int event_poll(struct file *f);
long event_read(struct file *f, void *buf, uint64_t n);
long event_write(struct file *f, const void *buf, uint64_t n);
void event_close(struct file *f);
void epoll_forget(struct file *f);
long event_name(struct file *f, char *buf, size_t n);
void event_tick(void);                          /* from the timer interrupt */
long sys_eventfd2(uint64_t initval, int flags);
long event_install(int kind, void *priv, int flags);   /* a new descriptor for it */

/* inotify.c: what happens in the filesystem, for inotify's watches */
#define INOTIFY_WATCHES   0             /* inotify_max[]: watches a user may have, */
#define INOTIFY_INSTANCES 1             /* instances a user may have, */
#define INOTIFY_QUEUED    2             /* events queued on one instance made from now on */
extern int inotify_max[3];
void inotify_defaults(void);
/* an inode's times set to now (fs/ramfs.c): FS_ATIME, FS_MTIME, FS_CTIME */
#define FS_ATIME 1
#define FS_MTIME 2
#define FS_CTIME 4
void fs_stamp(struct inode *ip, int what);
int64_t fs_seek_data(struct inode *ip, uint64_t off, int hole);    /* SEEK_DATA (0), SEEK_HOLE (1); -ENXIO */
void fs_atime(struct inode *ip, int strict);        /* a read: relatime's rule */
#define FSN_ACCESS      0x001
#define FSN_MODIFY      0x002
#define FSN_ATTRIB      0x004
#define FSN_OPEN        0x020
#define FSN_MOVED_FROM  0x040
#define FSN_MOVED_TO    0x080
#define FSN_CREATE      0x100
#define FSN_DELETE      0x200
#define FSN_DELETE_SELF 0x400
#define FSN_MOVE_SELF   0x800
void fsn_child(struct inode *dir, uint32_t mask, const char *name, size_t len, struct inode *child,
               uint32_t cookie);
void fsn_inode(struct inode *ip, uint32_t mask);
void fsn_read(struct file *f);                   /* f was read: its access time, FSN_ACCESS */
void fsn_self(struct inode *ip, uint32_t mask);    /* MOVE_SELF, DELETE_SELF (its watches end) */
void fsn_close(struct file *f);
uint32_t fsn_cookie(void);
long sys_inotify_init1(int flags);
long inotify_add(int fd, struct inode *ip, uint32_t mask);
long sys_inotify_rm_watch(int fd, int wd);
int inotify_poll(struct file *f);
long inotify_read(struct file *f, void *buf, uint64_t n);
long inotify_bytes(struct file *f);
void inotify_drop(void *priv);          /* the instance goes: its watches, its events */
long inotify_fdinfo(struct file *f, char *buf, size_t n);
/* pidfd.c */
struct proc;
int pidfd_poll(struct file *f);
long pidfd_create(int pid, int flags);
long sys_pidfd_open(int pid, unsigned flags);
int pidfd_target(int fd, int *thread);
struct proc *pidfd_proc(int fd, int *thread, long *err);
long pidfd_fdinfo(struct file *f, char *buf, size_t n);  /* its fdinfo lines */
long sys_timerfd_create(int clock, int flags);
long sys_timerfd_settime(int fd, int flags, const int64_t *its, int64_t *old);
long sys_timerfd_gettime(int fd, int64_t *its);
long sys_signalfd4(int fd, const uint64_t *mask, int flags);
long sys_epoll_create1(int flags);
long sys_epoll_ctl(int epfd, int op, int fd, const struct epoll_event_k *ev);
long epoll_wait_k(int epfd, struct epoll_event_k *events, int max, int64_t timeout);

/* /proc (procfs.c) */
struct proc;
void procfs_init(void);
int procfs_add(struct proc *p);         /* /proc/<pid>; -ENOMEM: not whole */
void procfs_owner(struct proc *p);              /* after its effective ids changed */
int procfs_sysctl_ro(struct inode *ip);         /* a read-only sysctl: not opened for writing */
int procfs_open(struct file *f);                /* /proc/<pid>/mem checked, and bound to its memory */
long procfs_mem_rw(struct file *f, uint64_t off, void *buf, uint64_t n, int write);
long procfs_pagemap_rw(struct file *f, uint64_t off, void *buf, uint64_t n, int write);
int procfs_locked(struct inode *ip);    /* in /proc, and not the kernel changing it */
int procfs_net_sysctl(struct inode *ip);        /* one of /proc/sys/net's (cred.c) */
int procfs_own_fd_dir(struct inode *ip);        /* /proc/<the caller's>/fd, its threads' comm */
void procfs_remove(int pid);           /* woken whenever any file may have become ready */

/* advisory locks (fs/lock.c) */
long lock_fcntl(struct file *f, int cmd, unsigned long arg);
long lock_flock(struct file *f, int op);
void lock_close_fd(struct file *f);
void lock_close_file(struct file *f);
long lease_set(struct file *f, long type);  /* F_SETLEASE */
long lease_get(struct file *f);             /* F_GETLEASE */
long lease_break(struct inode *ip, int write, int nonblock);  /* an open or truncate: leases broken, waited out */
void lease_close_file(struct file *f);
int lease_break_time(int secs);            /* set (>= 0) or read (-1) */
void lock_socket_gone(struct inode *ip);    /* (a socket's lock inode, and its locks) */
int lock_describe(char *buf, size_t n);

#endif

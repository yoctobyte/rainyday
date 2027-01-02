/* Rainyday: the Linux x86-64 syscall interface (the subset pxx and simple
   static programs use). Errors are returned as negative errno values.

   User memory: through uaccess.h (copy_from_user, copy_to_user, get_user,
   put_user; ticket 0024): arguments copied in once, results copied out,
   a bad pointer -EFAULT. Not yet: the data of read, write and kin, which
   goes down to the files and drivers as a user pointer checked against
   the process's regions (user_ok) and then used directly. */
#include "psi.h"
#include "endian.h"
#include "cgroup.h"
#include "bpfdev.h"
#define CLONE_INTO_CGROUP 0x200000000ULL
#define CLONE_CLEAR_SIGHAND 0x100000000ULL
#include <stdint.h>
#include "random.h"
#include "asm/fcntl.h"
#include "proc.h"
#include "vdso.h"
#include "landlock.h"
#include "keys.h"
#include "cred.h"
#include "mm.h"
#include "fs.h"
#include "fuse.h"
#include "fs/autofs.h"
#include "errno.h"
#include "kmalloc.h"
#include "uaccess.h"
#include "console.h"
#include "tty.h"
#include "net/socket.h"
#include "net/net.h"
#include "dev/blk.h"
long rtc_ioctl(uint64_t req, uint64_t arg);         /* dev/rtc.c */
#include "dev/fb.h"
#include "dev/input.h"
#include "dev/vfio.h"
#include "dev/vfio_platform.h"
#include "dev/dri.h"
#include "dev/usbfs.h"
#include "rulsw.h"
#include "spin.h"
#include "ntsync.h"
#include "kvm.h"
#include <rainyday/rpusb.h>             /* (RPUSB_HOST_MAX) */
#include "kprintf.h"
#include "lib/string.h"
#include "asm/trap.h"
#include "asm/unistd.h"
#include "asm/mman.h"
#include "asm/ioctls.h"
#ifdef ARCH_OWN_ABI
#include "asm/abi.h"
#endif
#include "asm/cpu.h"
#include "asm/clock.h"
#include "ns.h"
#include "uabi.h"
#include "ownabi.h"
#include "kprof.h"
#include "nospec.h"
#include "mm/swap.h"



#define O_ACCMODE    3
#define O_WRONLY     1
#define O_RDWR       2
#define O_CREAT      0100
#define O_EXCL       0200
#define O_TRUNC      01000
#define O_APPEND     02000
#define RWF_APPEND_K   0x10           /* preadv2/pwritev2's flags (sys_prwv, file_write) */
#define RWF_NOAPPEND_K 0x20
#define O_ASYNC      020000
#define O_CLOEXEC    02000000
#define O_NONBLOCK   04000

#define AT_FDCWD            (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR        0x200
#define AT_EMPTY_PATH       0x1000

#define F_DUPFD         0
#define F_GETFD         1
#define F_SETFD         2
#define F_GETFL         3
#define F_SETFL         4
#define F_DUPFD_CLOEXEC 1030


#define PATH_MAX 4096

/* ---- user memory ---------------------------------------------------- */

static int user_ok(uint64_t va, uint64_t n)
{
    return n == 0 || uvm_range_ok(current, va, n);
}

/* A user string (a path, a name) copied into the kernel once: the syscall
   then works on the copy, which another thread can neither change nor
   unmap under it (ticket 0020). slot 0-3 (mount takes four strings);
   the buffers are the thread's own, made on first use. Returns the copy's
   address, or 0: not a string of at most max bytes in its memory. */
uint64_t user_string(uint64_t va, uint64_t max, int slot)
{
    struct proc *p = current;
    if (!p->ustr[slot] && !(p->ustr[slot] = kmalloc(PATH_MAX))) {
        p->ustr_err = -ENOMEM;
        return 0;
    }
    long r = max > PATH_MAX ? -ENAMETOOLONG : uvm_strncpy(p, p->ustr[slot], va, max);
    p->ustr_err = r == -ENAMETOOLONG ? -ENAMETOOLONG : -EFAULT;
    if (r < 0)
        return 0;
    return (uint64_t)(unsigned long)p->ustr[slot];
}

/* why the last user_string gave 0: -EFAULT, -ENAMETOOLONG (a path with
   no terminator within PATH_MAX: Linux's getname), or -ENOMEM */
static long upath_err(void)
{
    return current->ustr_err ? current->ustr_err : -EFAULT;
}

static uint64_t user_path(uint64_t va, int slot)
{
    return user_string(va, PATH_MAX, slot);
}

/* ---- descriptors ---------------------------------------------------- */

/* A descriptor's file, as it is now, not held: for a look that does not
   sleep (poll's and select's scans, epoll's check that an fd still names
   its file). */
struct file *fd_peek(long fd)
{
    struct fdtable *t = current->fdt;
    if (!t || fd < 0 || fd >= t->max)
        return 0;
    return t->files[array_index_nospec(fd, t->max)];    /* (0163: Spectre v1) */
}

/* A descriptor's file, any kind: also one opened with O_PATH (for what
   Linux lets such a descriptor do: close, dup, fcntl, fstat, fchdir,
   fstatfs, setns, a base for the *at calls).

   The file is held until the syscall returns (ticket 0023): a syscall that
   sleeps with it (a read of a pipe, an accept) gives up the big lock, and
   another thread may close the descriptor meanwhile; close then drops only
   the table's reference, and the file, its pipe, socket or inode live
   until fd_release_held. A file already held this syscall is not held
   twice. */
struct file *fd_get_raw(long fd)
{
    struct proc *p = current;
    struct file *f = fd_peek(fd);
    if (!f)
        return 0;
    for (int i = 0; i < p->nheld; i++)
        if (p->held[i] == f)
            return f;
    if (p->nheld == p->held_max) {
        int n = p->held_max ? 2 * p->held_max : 8;
        struct file **h = kmalloc((uint64_t)n * sizeof *h);
        if (!h)
            return 0;                   /* (out of memory: as if no such descriptor) */
        if (p->nheld)
            memcpy(h, p->held, (uint64_t)p->nheld * sizeof *h);
        kfree(p->held);
        p->held = h;
        p->held_max = n;
    }
    p->held[p->nheld++] = file_dup(f);
    return f;
}

void fd_release_held(struct proc *p)
{
    /* (a last reference's close may sleep and look up again: one at a time) */
    while (p->nheld > 0)
        file_put(p->held[--p->nheld]);
}

/* the same for every other use: an O_PATH descriptor is not one (EBADF) */
struct file *fd_get(long fd)
{
    struct file *f = fd_get_raw(fd);
    return f && (f->flags & O_PATH) ? 0 : f;
}

/* the lowest descriptor the process may not use (RLIMIT_NOFILE) */
static int fd_limit(void)
{
    uint64_t n = current->rlim[7].cur;
    return n < NFILE ? (int)n : NFILE;
}

static int fd_put(struct fdtable *t, struct file *f, int lowest, int limit, int cloexec)
{
    int fd = fdtab_find(t, lowest, limit);
    if (fd >= 0) {
        t->files[fd] = f;
        t->cloexec[fd] = (uint8_t)(cloexec != 0);
    }
    return fd;
}

int fd_install_in(struct proc *p, struct file *f, int cloexec)
{
    uint64_t n = p->rlim[7].cur;
    int limit = n < NFILE ? (int)n : NFILE;
    if (!p->fdt)
        return -EBADF;
    return fd_put(p->fdt, f, 0, limit, cloexec);
}

int fd_install(struct file *f, int lowest, int cloexec)
{
    return fd_put(current->fdt, f, lowest, fd_limit(), cloexec);
}

/* the directory a *at() path is relative to */
static int at_dir(long dirfd, unsigned long path, struct path *dir)
{
    if (*(const char *)path == '/' || (int)dirfd == AT_FDCWD) {
        *dir = current->cwd;
        return 0;
    }
    struct file *f = fd_get_raw(dirfd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE || (f->inode->mode & S_IFMT) != S_IFDIR)
        return *(const char *)path ? -ENOTDIR : -ENOENT;    /* ("": Linux's getname says ENOENT first) */
    dir->mnt = f->mnt;
    dir->ip = f->inode;
    return 0;
}

/* ---- files ---------------------------------------------------------- */

/* O_PATH: a descriptor naming a place, for fstat, fchdir, the *at calls
   and the like; no permission on the file itself is needed, nothing is
   opened (a device, a FIFO), and with O_NOFOLLOW a symlink is itself */
static long open_path(struct path dir, const char *path, int flags)
{
    struct path at;
    int r = (flags & O_NOFOLLOW) ? fs_lookup_path_nofollow(dir, path, &at) : fs_lookup_path(dir, path, &at);
    if (r < 0)
        return r;
    if ((flags & O_DIRECTORY) && (at.ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    struct file *f = file_open_path(at.ip, flags & (O_DIRECTORY | O_NOFOLLOW));
    if (!f)
        return -ENOMEM;
    mount_hold(f->mnt = at.mnt ? at.mnt : mount_find(at.ip));
    int fd = fd_install(f, 0, flags & O_CLOEXEC);
    if (fd < 0)
        file_close(f);
    return fd;
}

static long open_at(long dirfd, unsigned long path, int flags, uint32_t mode);

static long sys_openat(long dirfd, unsigned long path, int flags, uint32_t mode)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    return open_at(dirfd, path, flags, mode);
}

/* openat with path already in the kernel (sys_openat's copy, openat2's) */
/* the second half of an open: ip found (at), the checks and the file
   made (open_at's, open_by_handle_at's) */
static long open_found(struct path at, int flags, int created)
{
    struct inode *ip = at.ip;
    int r;
    if (ip->autofs) {                   /* an automount opened: mounted first (fs/autofs.c) */
        if ((r = autofs_trigger(ip)) < 0)
            return r;
        if (!at.mnt)
            at.mnt = mount_find(ip);
        at = mount_down(at);
        ip = at.ip;
    }
    uint32_t type = ip->mode & S_IFMT;
    if (!type && ip->hidden && !(flags & O_PATH))
        return -ENXIO;                  /* (an anon inode, by /proc/PID/fd/N: not opened again, as Linux) */
    if ((flags & O_DIRECTORY) && type != S_IFDIR)
        return -ENOTDIR;
    if (type == S_IFDIR && (flags & O_ACCMODE) != 0)
        return -EISDIR;
    if (!created) {                     /* a new file may be opened as asked */
        int want = ((flags & O_ACCMODE) == O_WRONLY ? 0 : 4) |
                   ((flags & O_ACCMODE) != 0 || (flags & O_TRUNC) ? 2 : 0);
        if ((r = may(ip, want)) < 0)
            return r;
    }
    if ((flags & 01000000) && current->fsuid != ip->uid && !capable(CAP_FOWNER))
        return -EPERM;                  /* O_NOATIME: the owner's (Linux's may_open) */
    at.ip = ip;
    if (!at.mnt)
        at.mnt = mount_find(ip);
    int ll_notrunc = 0, ll_noioctl = 0;
    if (current->landlock) {            /* Landlock: the rights this open asks for */
        uint64_t want = type == S_IFDIR ? LL_READ_DIR :
                        ((flags & O_ACCMODE) != O_WRONLY ? LL_READ_FILE : 0) |
                        ((flags & O_ACCMODE) != 0 ? LL_WRITE_FILE : 0) | ((flags & O_TRUNC) ? LL_TRUNCATE : 0);
        if ((r = landlock_path(at, want)) < 0)
            return r;
        ll_notrunc = type == S_IFREG && landlock_path(at, LL_TRUNCATE) < 0;
        ll_noioctl = (type == S_IFCHR || type == S_IFBLK) && landlock_path(at, LL_IOCTL_DEV) < 0;
    }
    if ((type == S_IFCHR || type == S_IFBLK) && (mount_flags(at.mnt) & MNT_NODEV))
        return -EACCES;                 /* devices on a nodev mount do not open */
    if ((type == S_IFCHR || type == S_IFBLK) &&
        (r = cgdev_allowed(ip->mode, ip->rdev, ((flags & O_ACCMODE) != 1 ? DEV_READ : 0) |
                                                   ((flags & O_ACCMODE) != 0 ? DEV_WRITE : 0))) < 0)
        return r;                       /* (its cgroup's device program: a container's) */
    if (type != S_IFCHR && type != S_IFBLK && type != S_IFIFO && type != S_IFSOCK &&
        ((flags & O_ACCMODE) != 0 || (flags & O_TRUNC)) && (r = mount_writable(at)) < 0)
        return r;                       /* written through a read-only mount */
    if (type == S_IFREG && (flags & O_ACCMODE) != 0 && ip->execs > 0)
        return -ETXTBSY;                /* a program that is running */
    if (type == S_IFREG && !created &&
        (r = lease_break(ip, (flags & O_ACCMODE) != 0 || (flags & O_TRUNC), (flags & O_NONBLOCK) != 0)) < 0)
        return r;                       /* (a lease's holder told first, as Linux's break_lease) */
    if ((flags & O_ACCMODE) != 0 && !ip->ops && (ip->gen || ip->rw) && procfs_sysctl_ro(ip))
        return -EACCES;
    if ((flags & O_TRUNC) && type == S_IFREG && (flags & O_ACCMODE) != 0) {
        if (!created)
            file_kill_privs(ip, 0);
        if ((r = fs_truncate(ip, 0)) < 0)
            return r;                   /* (a memfd sealed against shrinking; the disk's error) */
        if (!created)
            fsn_inode(ip, FSN_MODIFY);
    }
    struct file *f;
    if ((ip->mode & S_IFMT) == S_IFCHR || (ip->mode & S_IFMT) == S_IFBLK) {
        int err;
        f = file_open_dev(ip, flags & ~O_CLOEXEC, &err);
        if (!f)
            return err;
    } else if ((ip->mode & S_IFMT) == S_IFIFO) {
        int err;
        inode_hold(ip);                 /* (held from now: fifo_open may sleep for the other side) */
        f = fifo_open(ip, flags & ~O_CLOEXEC, &err);
        if (f)
            f->held = ip;
        else
            inode_drop(ip);
        if (!f)
            return err;
    } else if ((ip->mode & S_IFMT) == S_IFSOCK) {
        return -ENXIO;
    } else {
        f = file_open_inode(ip, flags & ~O_CLOEXEC);
        if (!f)
            return -ENOMEM;
        if (ip->rw && (r = procfs_open(f)) < 0) {
            file_put(f);
            return r;
        }
        if (type == S_IFREG && ip->ops && ip->ops->opened &&
            (r = ip->ops->opened(ip, (flags & O_ACCMODE) != 0)) < 0) {
            file_put(f);
            return r;
        }
    }
    mount_hold(f->mnt = at.mnt);
    f->ll_notrunc = (uint8_t)ll_notrunc;
    f->ll_noioctl = (uint8_t)ll_noioctl;
    int fd = fd_install(f, 0, flags & O_CLOEXEC);
    if (fd < 0)
        file_close(f);
    else
        fsn_inode(ip, FSN_OPEN);
    return fd;
}

/* O_TMPFILE: a file with no name, in the directory named (its filesystem,
   its quota); written and then perhaps linked in by linkat (AT_EMPTY_PATH
   or /proc/self/fd/N, AT_SYMLINK_FOLLOW), unless O_EXCL. Made under a
   passing name and unlinked at once, still open. Only where the files
   are the kernel's own (RAM, ext2): elsewhere EOPNOTSUPP, as Linux */
#define O_TMPFILE_ 020000000
static long open_tmpfile(struct path dir, const char *path, int flags, uint32_t mode)
{
    static uint32_t seq;
    if (!(flags & O_DIRECTORY) || (flags & O_CREAT) || (flags & O_ACCMODE) == 0)
        return -EINVAL;
    struct path d;
    int r = fs_lookup_path(dir, path, &d);
    if (r < 0)
        return r;
    if ((d.ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if (d.ip->ops ? !d.ip->ops->tmpfile : (d.ip->gen || d.ip->dyn_list || d.ip->dyn_next || procfs_locked(d.ip)))
        return -EOPNOTSUPP;
    if ((r = landlock_parent(d, "#", LL_MAKE_REG)) < 0)
        return r;
    char name[24];
    struct inode *ip = 0;
    for (int tries = 0;; tries++) {
        ksnprintf(name, sizeof name, "#%u", ++seq);
        ip = 0;
        r = fs_create(d, name, S_IFREG | (mode & 07777) | S_UMASK, &ip);
        if (r != -EEXIST || tries > 16)
            break;
    }
    if (r < 0)
        return r;
    long fd = open_found((struct path){ d.mnt, ip }, flags & ~(O_TMPFILE_ | O_DIRECTORY | O_TRUNC), 1);
    fs_unlink(d, name);                 /* (open or not: never seen by name for long) */
    if (fd >= 0)
        ip->tmpfile = !(flags & O_EXCL);
    return fd;
}

static long open_at(long dirfd, unsigned long path, int flags, uint32_t mode)
{
    struct path dir;
    struct inode *ip;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    if (flags & O_PATH)
        return open_path(dir, (const char *)path, flags);
    if (flags & O_TMPFILE_)
        return open_tmpfile(dir, (const char *)path, flags, mode);
    int created = 0;
    struct path at = { 0, 0 };          /* where it was found */
    if ((flags & O_CREAT) && current->landlock) {   /* (made: Landlock's make-reg where it goes) */
        struct path t;
        if (fs_lookup_path(dir, (const char *)path, &t) == -ENOENT &&
            (r = landlock_parent(dir, (const char *)path, LL_MAKE_REG)) < 0)
            return r;
    }
    if (flags & O_CREAT) {
create:
        ip = 0;                         /* (not set for "." or "..") */
        r = fs_create(dir, (const char *)path, S_IFREG | (mode & 07777) | S_UMASK, &ip);
        created = r == 0;
        struct inode *pdir;
        if (r == -EEXIST && !(flags & O_EXCL) && ip && (ip->mode & S_IFMT) != S_IFLNK &&
            fs_lookup_parent(dir, (const char *)path, &pdir) == 0 &&
            may_create_in_sticky(pdir, ip) < 0)
            return -EACCES;             /* (a symlink there: protected_symlinks') */
        if (r == -EEXIST && !(flags & O_EXCL) &&
            (r = flags & O_NOFOLLOW ? fs_lookup_path_nofollow(dir, (const char *)path, &at)
                                    : fs_lookup_path(dir, (const char *)path, &at)) == 0) { /* follows a symlink */
            ip = at.ip;
            if ((flags & O_NOFOLLOW) && (ip->mode & S_IFMT) == S_IFLNK)
                return -ELOOP;
            if ((ip->mode & S_IFMT) == S_IFDIR)
                return -EISDIR;         /* (O_CREAT through a symlink to a directory, as to one) */
        }
        /* made: found again for its mount (a file has no parent to find
           it by: move_mount onto the descriptor, statx's mount id) */
        if (created) {
            ip->pins++;
            if (fs_lookup_path_nofollow(dir, (const char *)path, &at) == 0 && at.ip != ip)
                at.mnt = 0;
            ip->pins--;
            if (ip->nlink == 0 && ip->ops) {    /* (removed again meanwhile: made anew) */
                inode_reclaim(ip);
                at.mnt = 0;
                goto create;
            }
        }
    } else if (flags & O_NOFOLLOW) {
        if ((r = fs_lookup_path_nofollow(dir, (const char *)path, &at)) == 0)
            ip = at.ip;
        if (r == 0 && (ip->mode & S_IFMT) == S_IFLNK)
            r = -ELOOP;
    } else if ((r = fs_lookup_path(dir, (const char *)path, &at)) == 0) {
        ip = at.ip;
    }
    if (r < 0)
        return r;
    at.ip = ip;
    return open_found(at, flags, created);
}

/* a program's last close of f: a connection with SO_LINGER's time waits */
static void close_lingers(struct file *f)
{
    int mine = 1;                       /* (this call's own hold, fd_get_raw's, is no other user) */
    for (int i = 0; i < current->nheld; i++)
        mine += current->held[i] == f;
    if (f->kind != FILE_SOCKET || f->refs != mine || f->sock->domain != AF_INET || f->sock->type != SOCK_STREAM ||
        !f->sock->o.linger)
        return;
    if (f->watched)
        epoll_forget(f);                /* (no events of it meanwhile) */
    tcp_linger(f->sock);
}

long sys_close(long fd)
{
    struct file *f = fd_get_raw(fd);
    if (!f)
        return -EBADF;
    fdtab_clear(current->fdt, (int)fd);
    close_lingers(f);
    file_close(f);
    return 0;
}

/* /dev/random, /dev/urandom, getrandom: the generator is seeded at boot,
   so none of them ever has to wait */
static long random_fill(void *buf, uint64_t n)
{
    if (n > 0x7FFFF000)
        n = 0x7FFFF000;                 /* (Linux's most for one call) */
    random_bytes(buf, n);
    return (long)n;
}

static long sleep_ticks(uint64_t deadline, unsigned long rem);

/* /dev/kmsg: one record a read (it must fit: EINVAL), waiting for one
   unless O_NONBLOCK; EPIPE once if the reader's records were overwritten */
static long kmsg_read(struct file *f, void *buf, uint64_t n, int nonblock)
{
    for (;;) {
        long r = klog_record(&f->off, &f->seen, buf, n);
        if (r != 0)
            return r;
        if (nonblock)
            return -EAGAIN;
        if (sleep_ticks(ticks + HZ / 10, 0) < 0)
            return -EINTR;
    }
}

/* a write: one message ("<N>" its priority), as Linux at most 1 KiB of it
   kept (LOG_LINE_MAX's spirit); the whole write taken */
static long kmsg_write(const void *buf, uint64_t n)
{
    klog_inject(buf, n < 1024 ? n : 1024);
    return (long)n;
}

/* a file's read and write: buf is kernel memory, always (the syscalls'
   data comes through rw_user; sendfile, splice and nbd use their own) */
static long file_read(struct file *f, void *buf, uint64_t n, uint64_t *off)
{
    if ((f->flags & O_ACCMODE) == O_WRONLY)
        return -EBADF;
    int nonblock = (f->flags & O_NONBLOCK) != 0;
    switch (f->kind) {
    case FILE_CONSOLE: return tty_read(f->tty, (char *)buf, n, nonblock);
    case FILE_PTM:     return pty_master_read(f->tty, (char *)buf, n, nonblock);
    case FILE_PIPE:    return pipe_read(f->pipe, (char *)buf, n, nonblock);
    case FILE_SOCKET:  current->net_use = f->sock->net; return sock_read(f->sock, (char *)buf, n, nonblock);
    case FILE_NULL:    return 0;
    case FILE_ZERO:    memset((void *)buf, 0, n); return (long)n;
    case FILE_RANDOM:  return random_fill(buf, n);
    case FILE_RTC:     return -EINVAL;     /* (its interrupts are not offered) */
    case FILE_KMSG:    return kmsg_read(f, buf, n, nonblock);
    case FILE_FB:      return fb_rw(off, (void *)buf, n, 0);
    case FILE_EVDEV:   return evdev_read(f, (void *)buf, n);
    case FILE_MOUSEDEV: return mousedev_read(f, (void *)buf, n);
    case FILE_UINPUT:  return uinput_read(f, (void *)buf, n);
    case FILE_FUSE:    return fuse_dev_read(f, (void *)buf, n);
    case FILE_DRI:     return dri_read(f, (void *)buf, n);
    case FILE_DRIHOST: return drihost_read(f, (void *)buf, n);
    case FILE_USBFS:   return usbfs_read(f, off, (void *)buf, n);
    case FILE_USBHOST: return usbhost_read(f, (void *)buf, n);
    case FILE_RULSW:   return rulsw_read(f, (void *)buf, n);
    case FILE_TUN:     return tun_read(f, (void *)buf, n);
    case FILE_VFIO_DEV: return vfio_dev_rw(f, off, (void *)buf, n, 0);
    case FILE_LOOPCTL: return -EINVAL;
    case FILE_FSCTX:   return -ENODATA;    /* (no messages kept) */
    case FILE_EVENTFD: case FILE_TIMERFD: case FILE_SIGNALFD: case FILE_INOTIFY:
        return event_read(f, (void *)buf, n);
    case FILE_EPOLL:   return -EINVAL;
    case FILE_BLOCK: {
        long r = blkdev_file_rw(blk_find(f->inode->rdev), *off, (void *)buf, n, 0, f->flags & O_DIRECT);
        if (r > 0)
            *off += (uint64_t)r;
        return r;
    }
    }
    if (!f->inode)                      /* a pidfd, vfio container or group, fence, dma-buf: no read of
                                           their own (Linux: EINVAL), and no inode (ticket 0055) */
        return -EINVAL;
    if ((f->inode->mode & S_IFMT) == S_IFDIR)
        return -EISDIR;
    long r;
    if (!f->mm && !f->pagemap && f->inode->gen && !f->inode->ops && !f->inode->rw) {
        if (!f->gen || *off == 0) {     /* (a read from 0 makes it anew, as seq_file after a seek to 0) */
            char *g;
            long len = fs_gen(f->inode, &g);
            if (len < 0)
                return len;
            kfree(f->gen);
            f->gen = g, f->gen_len = (uint64_t)len;
        }
        r = 0;
        if (f->gen_len > *off) {
            r = (long)(f->gen_len - *off < n ? f->gen_len - *off : n);
            memcpy(buf, f->gen + *off, (size_t)r);
        }
    } else
        r = f->mm ? procfs_mem_rw(f, *off, buf, n, 0) :
            f->pagemap ? procfs_pagemap_rw(f, *off, (void *)buf, n, 0) : fs_read(f->inode, *off, (void *)buf, n);
    if (r > 0) {
        *off += (uint64_t)r;
        fsn_read(f);
    }
    return r;
}

/* RLIMIT_FSIZE: may a regular file reach size bytes; if not, SIGXFSZ
   (Linux's inode_newsize_ok, generic_write_check_limits; ticket 0066) */
static int fsize_ok(uint64_t size)
{
    uint64_t lim = current->rlim[1].cur;
    if (lim == ~0ULL || size <= lim)
        return 1;
    signal_send(current, SIGXFSZ);
    return 0;
}

static long file_write(struct file *f, const void *buf, uint64_t n, uint64_t *off)
{
    if ((f->flags & O_ACCMODE) == 0)
        return -EBADF;
    switch (f->kind) {
    case FILE_CONSOLE: return tty_write(f->tty, (const char *)buf, n, (f->flags & O_NONBLOCK) != 0);
    case FILE_PTM:     return pty_master_write(f->tty, (const char *)buf, n);
    case FILE_PIPE:    return pipe_write(f->pipe, (const char *)buf, n, (f->flags & O_NONBLOCK) != 0);
    case FILE_SOCKET:  current->net_use = f->sock->net; return sock_write(f->sock, (const char *)buf, n, (f->flags & O_NONBLOCK) != 0);
    case FILE_NULL:    return (long)n;
    case FILE_ZERO:    return f->inode && f->inode->rdev == DEV_FULL ? -ENOSPC : (long)n;
    case FILE_RANDOM:                   /* mixed in, credited nothing */
        random_add((const void *)buf, n);
        return (long)n;
    case FILE_RTC:     return -EINVAL;
    case FILE_KMSG:    return kmsg_write(buf, n);
    case FILE_FB:      return fb_rw(off, (void *)buf, n, 1);
    case FILE_EVDEV:   return evdev_write(f, (const void *)buf, n);
    case FILE_MOUSEDEV: return mousedev_write(f, (const void *)buf, n);
    case FILE_UINPUT:  return uinput_write(f, (const void *)buf, n);
    case FILE_FUSE:    return fuse_dev_write(f, (const void *)buf, n);
    case FILE_DRI:     return -EINVAL;
    case FILE_DRIHOST: return drihost_write(f, (const void *)buf, n);
    case FILE_USBFS:   return -EINVAL;
    case FILE_USBHOST: return usbhost_write(f, (const void *)buf, n);
    case FILE_RULSW:   return rulsw_write(f, (const void *)buf, n);
    case FILE_TUN:     return tun_write(f, (const void *)buf, n);
    case FILE_VFIO_DEV: return vfio_dev_rw(f, off, (void *)buf, n, 1);
    case FILE_LOOPCTL: return -EINVAL;
    case FILE_FSCTX:   return -EINVAL;
    case FILE_EVENTFD: case FILE_TIMERFD: case FILE_SIGNALFD: case FILE_EPOLL:
        return event_write(f, (const void *)buf, n);
    case FILE_INOTIFY: return -EINVAL;
    case FILE_BLOCK: {
        long r = blkdev_file_rw(blk_find(f->inode->rdev), *off, (void *)buf, n, 1, f->flags & O_DIRECT);
        if (r > 0)
            *off += (uint64_t)r;
        return r;
    }
    }
    if (!f->inode)                      /* (as in file_read) */
        return -EINVAL;
    /* O_APPEND, or this call's RWF_APPEND; RWF_NOAPPEND: at the offset
       asked for though O_APPEND (musl's pwrite asks so, as Linux 6.9) */
    if (((f->flags & O_APPEND) && !(current->rwf & RWF_NOAPPEND_K)) || (current->rwf & RWF_APPEND_K))
        *off = f->inode->size;
    if (!f->mm && n > (uint64_t)INT64_MAX - *off) {        /* (a file's end: INT64_MAX, Linux's MAX_LFS_FILESIZE) */
        if (*off >= (uint64_t)INT64_MAX)
            return -EFBIG;
        n = (uint64_t)INT64_MAX - *off;
    }
    if (n && (f->inode->mode & S_IFMT) == S_IFREG && current->rlim[1].cur != ~0ULL) {
        uint64_t lim = current->rlim[1].cur;
        if (*off >= lim) {              /* (at or past the limit: nothing, and the signal) */
            fsize_ok(*off + 1);
            return -EFBIG;
        }
        if (n > lim - *off)
            n = lim - *off;             /* (up to it: what fits) */
    }
    if (n)
        file_kill_privs(f->inode, 0);
    if (f->inode->psi_res || f->psi_trig || cgroup_pressure_file(f->inode, 0, 0, 0))
        return psi_trig_write(f, buf, n);       /* (a trigger: no offset, no data kept) */
    long r = f->mm ? procfs_mem_rw(f, *off, (void *)buf, n, 1) : fs_write(f->inode, *off, (const void *)buf, n);
    if (r > 0) {
        *off += (uint64_t)r;
        fsn_inode(f->inode, FSN_MODIFY);
    }
    return r;
}

long file_kwrite(struct file *f, const void *buf, uint64_t n, uint64_t *off)
{
    return file_write(f, buf, n, off);
}

/* the caller's core file, as Linux makes one: by its own rights, through no
   symlink at the end, a regular file of its own with one name, emptied */
struct file *file_create_core(const char *path)
{
    struct proc *p = current;
    uint64_t had = p->rlim[7].cur;
    struct path dir;
    if (at_dir(AT_FDCWD, (unsigned long)path, &dir) < 0)
        return 0;
    if (landlock_parent(dir, path, LL_REMOVE_FILE) == 0)
        fs_unlink(dir, path);           /* (what has the name goes first: a core before, a link) */
    p->rlim[7].cur = NFILE_HARD;        /* (it may die of having no descriptor left) */
    long fd = open_at(AT_FDCWD, (unsigned long)path, O_CREAT | O_NOFOLLOW | O_LARGEFILE | O_RDWR | O_NONBLOCK, 0600);
    p->rlim[7].cur = had;
    if (fd < 0)
        return 0;
    struct file *f = fd_get(fd);
    if (f)
        f->refs++;
    sys_close(fd);
    if (!f)
        return 0;
    struct inode *ip = f->inode;
    if (f->kind != FILE_INODE || !ip || (ip->mode & S_IFMT) != S_IFREG || ip->nlink != 1 || ip->uid != p->fsuid ||
        fs_truncate(ip, 0) < 0) {
        file_close(f);
        return 0;
    }
    return f;
}

/* a file with positions: pread, pwrite and lseek work on it */
static int seekable(struct file *f)
{
    return f->kind == FILE_INODE || f->kind == FILE_BLOCK || f->kind == FILE_FB || f->kind == FILE_VFIO_DEV;
}

/* ---- the data of read and write (ticket 0024) ----

   read, write, pread, pwrite and their vector forms copy the data through
   a kernel buffer of at most 64 KiB: below here no file, driver, pipe or
   socket sees a user address (sendfile, splice and nbd already hand those
   paths kernel memory: one rule), and a bad buffer is EFAULT, never a
   kill. The vector forms gather into the one buffer: a writev to a
   datagram socket is one datagram, as on Linux. In pieces of 64 KiB, where
   pieces change nothing one could see:
     a read   of a file with positions, /dev/zero or /dev/random goes on to
              the full count; of anything else (pipe, tty, socket, device)
              it is what one read brought, as a short read may be;
     a write  goes on while each piece is taken whole: a blocking pipe or
              stream gets all of it, a write of up to PIPE_BUF is one
              piece (atomic), and a datagram is one piece (so at most
              64 KiB: the most a UDP datagram holds).
   An arch whose user memory is plain memory checked by range
   (UACCESS_DIRECT: Xtensa, no MMU, nothing faults) hands the user's
   buffer straight down: no buffer, no second copy, on the small boards. */
#define RW_BOUNCE   65536
#define MAX_RW      0x7FFFF000ull       /* (Linux's most for one call) */

static long rw_user(struct file *f, const struct seg *v, long cnt, uint64_t *off, int write)
{
    /* an offset is a loff_t: past INT64_MAX ("negative") refused, as Linux
       (pread/pwrite's EINVAL), but for /proc/pid/mem, whose offsets are
       addresses. fs_write's off + n must never wrap (ticket 0163: it
       indexed its page array with the wrapped offset's page). */
    if (!f->mm && (int64_t)*off < 0)
        return -EINVAL;
    uint64_t total = 0;
    for (long i = 0; i < cnt; i++) {
        if (v[i].len > MAX_RW)
            return -EINVAL;
        if (!user_ok(v[i].base, v[i].len))
            return -EFAULT;             /* (before anything is taken off a queue) */
        total += v[i].len;
    }
    if (!f->mm && total > (uint64_t)INT64_MAX - *off)
        return -EINVAL;                 /* (an end past INT64_MAX: Linux's rw_verify_area) */
    if (total > MAX_RW)
        total = MAX_RW;
#if UACCESS_DIRECT
    long done = 0;
    for (long i = 0; i < cnt && (uint64_t)done < total; i++) {
        uint64_t n = v[i].len < total - (uint64_t)done ? v[i].len : total - (uint64_t)done;
        void *p = (void *)(unsigned long)v[i].base;
        long r = write ? file_write(f, p, n, off) : file_read(f, p, n, off);
        if (r < 0)
            return done ? done : r;
        done += r;
        if ((uint64_t)r < n)
            break;
    }
    return done;
#else
    /* /dev/null and /dev/zero take a write without looking at it, as
       Linux; /dev/zero's read is a copy from zeros kept for it, not a
       memset and a copy (ticket 0081: dd to /dev/null ran at a third of
       Linux's rate). The access mode is checked as for any file. */
    if (f->kind == FILE_NULL || f->kind == FILE_ZERO) {
        static const char zeros[RW_BOUNCE];
        long r = write ? file_write(f, zeros, 0, off) : file_read(f, (void *)zeros, 0, off);
        if (r < 0)
            return r;
        if (write)
            return (long)total;
        if (f->kind == FILE_ZERO) {
            uint64_t done = 0;
            while (done < total) {
                uint64_t want = total - done < RW_BOUNCE ? total - done : RW_BOUNCE;
                if (seg_copy(v, cnt, done, (char *)zeros, want, 1))
                    return done ? (long)done : -EFAULT;
                done += want;
                if (done < total && syscall_break())
                    break;              /* (a signal: what was done, as before) */
            }
            return (long)done;
        }
    }
    if (total && f->kind == FILE_SOCKET && sock_tcp(f->sock)) {
        /* a TCP stream's: straight from its ring, or into it */
        current->net_use = f->sock->net;
        if (write)
            return tcp_send_user(f->sock, v, cnt, total, (f->flags & O_NONBLOCK) != 0);
        return tcp_recv_user(f->sock, v, cnt, 0, total, (f->flags & O_NONBLOCK) != 0, 0);
    }
    /* (/dev/fuse and /dev/usb-host move one message a call, however big:
       in one piece) */
    uint64_t most = f->kind == FILE_FUSE ? FUSE_DEV_MAX : f->kind == FILE_USBHOST ? RPUSB_HOST_MAX
                  : f->kind == FILE_BLOCK ? BLK_RAW_MAX : RW_BOUNCE;     /* (a disk: its large requests) */
    uint64_t room = total < most ? total : most;
    if (!write && (f->kind == FILE_USBHOST || f->kind == FILE_FUSE)) {
        /* its next message's size, not the most one may be (a megabyte; a
           FUSE server's buffer takes 128 KiB of data and most requests are
           100 bytes: a mapping made and undone for each) */
        for (int tries = 0;; tries++) {
            long need = f->kind == FILE_FUSE ? fuse_dev_next_len(f) : usbhost_next_len(f);
            if (need < 0)
                return need;
            if ((uint64_t)need > total)
                break;                  /* (too small a buffer: the read says EINVAL) */
            char *k = kmalloc((uint64_t)need);
            if (!k)
                return -ENOMEM;
            long r = file_read(f, k, (uint64_t)need, off);
            if (r > 0 && seg_copy(v, cnt, 0, k, (uint64_t)r, 1))
                r = -EFAULT;
            kfree(k);
            if (r != -EINVAL || tries >= 8)
                return r;               /* (EINVAL: another reader took it, and the next is bigger) */
        }
    }
    if (write && f->kind == FILE_SOCKET && total > room && f->sock->type != SOCK_STREAM)
        return -EMSGSIZE;               /* (a datagram goes whole or not at all: it went as several) */
    char *k = kmalloc(room ? room : 1);
    if (!k)
        return -ENOMEM;
    int read_on = seekable(f) || f->kind == FILE_ZERO || f->kind == FILE_RANDOM;
    uint64_t done = 0;
    long r;
    for (;;) {
        uint64_t want = total - done < room ? total - done : room;
        if (write) {
            r = seg_copy(v, cnt, done, k, want, 0);
            if (r == 0)
                r = file_write(f, k, want, off);
        } else {
            r = file_read(f, k, want, off);
            if (r > (long)want)
                r = (long)want;
            if (r > 0 && seg_copy(v, cnt, done, k, (uint64_t)r, 1))
                r = -EFAULT;            /* (unmapped since it was looked at) */
        }
        if (r < 0)
            break;
        done += (uint64_t)r;
        if ((uint64_t)r < want || done >= total || (!write && !read_on))
            break;
        current->nosigpipe = f->kind == FILE_SOCKET;   /* (part of it is sent: if the peer goes now, that is the answer) */
        int sb = syscall_break();      /* (a long one: others run; a signal ends /dev/zero's and
                                           urandom's with what was done, a file's only SIGKILL, as Linux) */
        if (sb == 2 || (sb && (f->kind == FILE_ZERO || f->kind == FILE_RANDOM)))
            break;
    }
    current->nosigpipe = 0;
    kfree(k);
    return done ? (long)done : r;
#endif
}

static long sys_read(long fd, uint64_t buf, uint64_t n)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    struct seg v = { buf, n };
    return rw_user(f, &v, 1, &f->off, 0);
}

static long sys_write(long fd, uint64_t buf, uint64_t n)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    struct seg v = { buf, n };
    return rw_user(f, &v, 1, &f->off, 1);
}


/* sendfile: through a kernel buffer (the file paths accept kernel memory) */
static long sys_sendfile(long out_fd, long in_fd, unsigned long offp, uint64_t count, int small)
{
    struct file *in = fd_get(in_fd), *out = fd_get(out_fd);
    if (!in || !out)
        return -EBADF;
    /* (an end not open that way: EBADF before any read, as Linux; a read
       end into itself waited on its own empty pipe) */
#define SF_MODED(f) ((f)->kind == FILE_PIPE || (f)->kind == FILE_INODE)  /* (whose flags say) */
    if ((SF_MODED(in) && (in->flags & O_ACCMODE) == O_WRONLY) ||
        (SF_MODED(out) && (out->flags & O_ACCMODE) == 0))
        return -EBADF;
#undef SF_MODED
    uint64_t off = 0, *offv = &in->off;
    if (offp) {
        uint32_t o32 = 0;               /* (small: a 32-bit program's old off_t) */
        if (small ? get_user(o32, offp) : get_user(off, offp))
            return -EFAULT;
        if (small)
            off = (uint64_t)(int64_t)(int32_t)o32;
        if ((int64_t)off < 0)
            return -EINVAL;
        offv = &off;
    }
    char *buf = kmalloc(16384);
    if (!buf)
        return -ENOMEM;
    long done = 0;
    while ((uint64_t)done < count) {
        uint64_t want = count - (uint64_t)done < 16384 ? count - (uint64_t)done : 16384;
        long r = file_read(in, buf, want, offv);
        if (r <= 0) {
            if (r < 0 && !done)
                done = r;
            break;
        }
        long w = file_write(out, buf, (uint64_t)r, &out->off);
        /* what the output did not take is not sent: a file's offset goes
           back to it (a socket or pipe that took part of a chunk) */
        if (w < r && in->kind == FILE_INODE)
            *offv -= (uint64_t)(r - (w > 0 ? w : 0));
        if (w < 0) {
            if (!done)
                done = w;
            break;
        }
        done += w;
        /* from a stream (tty, pipe, socket), what one read brought: reading
           on would block, or swallow an end of file the caller should see */
        if (w < r || in->kind != FILE_INODE || syscall_break() == 2)
            break;
    }
    kfree(buf);
    uint32_t o32 = (uint32_t)off;
    if (offp && done >= 0 && (small ? put_user(o32, offp) : put_user(off, offp)))
        return -EFAULT;
    return done;
}

static long sys_pread(long fd, uint64_t buf, uint64_t n, uint64_t off, int write)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (!seekable(f))
        return -ESPIPE;
    struct seg v = { buf, n };
    return rw_user(f, &v, 1, &off, write);
}

/* an iovec array, copied in once (count already at most 1024): a kernel
   copy to kfree, or 0 with *err (as segments: iov_segs) */
static unsigned long iov_copy_in(unsigned long iov, long count, long *err)
{
    uint64_t n = (uint64_t)count * IOVEC_SIZE;
    void *k = kmalloc(n ? n : 1);
    if (!k) {
        *err = -ENOMEM;
        return 0;
    }
    if (copy_from_user(k, iov, n)) {
        kfree(k);
        *err = -EFAULT;
        return 0;
    }
    return (unsigned long)k;
}

/* the iovecs as segments (the user's layout: 32- or 64-bit words), to
   kfree; or 0 with *err */
static struct seg *iov_segs(unsigned long iov, long count, long *err)
{
    if (count < 0 || count > 1024) {
        *err = -EINVAL;
        return 0;
    }
    unsigned long kiov = iov_copy_in(iov, count, err);
    if (!kiov)
        return 0;
    struct seg *v = kmalloc(count ? (uint64_t)count * sizeof *v : 1);
    if (v)
        for (long i = 0; i < count; i++) {
            v[i].base = iov_base(kiov, i);
            v[i].len = iov_len(kiov, i);
        }
    else
        *err = -ENOMEM;
    kfree((void *)kiov);
    /* a length that is negative as a ssize_t, or lengths whose sum is:
       EINVAL (Linux's import_iovec) */
    uint64_t total = 0, top = UWORD == 4 ? 0x7FFFFFFFull : 0x7FFFFFFFFFFFFFFFull;
    for (long i = 0; v && i < count; i++) {
        if (v[i].len > top || total + v[i].len > top) {
            kfree(v);
            *err = -EINVAL;
            return 0;
        }
        total += v[i].len;
    }
    return v;
}

static long sys_rwv(long fd, unsigned long iov, long count, int write)
{
    long r;
    struct seg *v = iov_segs(iov, count, &r);
    if (!v)
        return r;
    struct file *f = fd_get(fd);
    r = f ? rw_user(f, v, count, &f->off, write) : -EBADF;
    kfree(v);
    return r;
}

/* (64 bits on every arch: a file offset does not fit a 32-bit long) */
static int64_t sys_lseek(long fd, int64_t off, int whence)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind == FILE_NULL || f->kind == FILE_ZERO || f->kind == FILE_RANDOM)
        return 0;
    if (f->kind == FILE_DMABUF)
        return dribuf_lseek(f, off, whence);     /* (SEEK_END: its size, as Mesa asks it) */
    if (f->kind == FILE_KMSG) {         /* (to the first record, past the last; SEEK_DATA: as the end) */
        if (off != 0)
            return -ESPIPE;
        if (whence == 0)
            klog_first(&f->off, &f->seen);
        else if (whence == 2 || whence == 3)
            klog_end(&f->off, &f->seen);
        else
            return -EINVAL;
        return 0;
    }
    if (!seekable(f))
        return -ESPIPE;
    int64_t base;
    if (whence == 3 || whence == 4) {   /* SEEK_DATA, SEEK_HOLE: a file's */
        if (f->kind != FILE_INODE || !f->inode || (f->inode->mode & S_IFMT) != S_IFREG)
            return -EINVAL;
        if (off < 0)
            return -ENXIO;
        int64_t r = fs_seek_data(f->inode, (uint64_t)off, whence == 4);
        if (r >= 0)
            f->off = (uint64_t)r;
        return r;
    }
    switch (whence) {
    case 0: base = 0; break;
    case 1: base = (int64_t)f->off; break;
    case 2: base = f->kind == FILE_BLOCK ? (int64_t)blkdev_size(blk_find(f->inode->rdev)) :
                   f->kind == FILE_FB ? (int64_t)fb_size() : (int64_t)f->inode->size; break;
    default: return -EINVAL;
    }
    int64_t to;
    if (__builtin_add_overflow(base, off, &to) || to < 0)
        return -EINVAL;                 /* (past INT64_MAX, or before 0: Linux's vfs_setpos) */
    f->off = (uint64_t)to;
    return to;
}

struct linux_stat {
#ifdef ARCH_S390_ABI
    uint64_t dev, ino, nlink;
    uint32_t mode, uid, gid, pad0;
    uint64_t rdev;
    int64_t size;
    uint64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    int64_t blksize, blocks, reserved[3];
#elif defined ARCH_GENERIC_STAT         /* (asm-generic's: every arch since 2008) */
    uint64_t dev, ino;
    uint32_t mode, nlink, uid, gid;
    uint64_t rdev, pad0;
    int64_t size;
    int32_t blksize, pad1;
    int64_t blocks;
    uint64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    int32_t reserved[2];
#else
    uint64_t dev, ino, nlink;
    uint32_t mode, uid, gid, pad0;
    uint64_t rdev;
    int64_t size, blksize, blocks;
    uint64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    int64_t reserved[3];
#endif
};

static void fill_stat(struct inode *ip, struct linux_stat *st)
{
    if (ip->ops && ip->ops->refresh)
        ip->ops->refresh(ip);
    memset(st, 0, sizeof *st);
    st->dev = ip->dev ? ip->dev : 1;
    st->ino = ip->ino;
    st->nlink = ip->dyn_nlink ? ip->dyn_nlink(ip) : ip->nlink;
    st->mode = ip->mode;
    st->uid = userns_show(0, ip->uid);
    st->gid = userns_show(1, ip->gid);
    st->size = (int64_t)ip->size;
    st->blksize = PAGE_SIZE;
    st->blocks = (int64_t)(ip->sb ? ip->blocks : fs_resident(ip) * (PAGE_SIZE / 512));
    st->atime = ip->atime;
    st->atime_ns = ip->atime_ns;
    st->mtime = ip->mtime;
    st->mtime_ns = ip->mtime_ns;
    st->ctime = ip->ctime;
    st->ctime_ns = ip->ctime_ns;
    st->rdev = ip->rdev;
}

#ifdef ARCH_STAT64
#ifdef ARCH_OWN_STAT64
#include "asm/stat64.h"
#else
/* struct stat64 of ARM's and i386's 32-bit ABIs (their uapi asm/stat.h) */
struct stat64_k {
    uint64_t dev;
    uint32_t pad0, ino32, mode, nlink, uid, gid;
    uint64_t rdev;
    uint32_t pad3;
    int64_t size;
    uint32_t blksize;
    uint64_t blocks;
    uint32_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    uint64_t ino;
};
_Static_assert(sizeof(struct stat64_k) == (_Alignof(struct { uint64_t v; }) == 4 ? 96 : 104), "stat64");       /* (i386 aligns to 4) */
#endif

#ifndef ARCH_OWN_STAT64
/* the first struct stat, of 32-bit longs (stat, lstat, fstat) */
struct stat_old_k {
    uint32_t dev, ino;
    uint16_t mode, nlink, uid, gid;
    uint32_t rdev, size, blksize, blocks;
    uint32_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns, pad[2];
};
_Static_assert(sizeof(struct stat_old_k) == 64, "old stat");
#endif

static long stat_out_old(unsigned long out, const struct linux_stat *s)
{
    struct stat_old_k k;
    memset(&k, 0, sizeof k);
    k.dev = (uint32_t)s->dev;
    k.ino = (uint32_t)ino_out(s->ino);
    k.mode = (__typeof__(k.mode))s->mode;
    k.nlink = (__typeof__(k.nlink))s->nlink;
    k.uid = (__typeof__(k.uid))s->uid;
    k.gid = (__typeof__(k.gid))s->gid;
    if (k.uid != s->uid)
        k.uid = 65534;                  /* (an id of 16 bits: the overflow one, as Linux) */
    if (k.gid != s->gid)
        k.gid = 65534;
    if (k.ino != ino_out(s->ino) || k.nlink != s->nlink || s->size > 0x7FFFFFFF)
        return -EOVERFLOW;
    k.rdev = (uint32_t)s->rdev;
    k.size = (uint32_t)s->size;
    k.blksize = (uint32_t)s->blksize;
    k.blocks = (uint32_t)s->blocks;
    k.atime = (uint32_t)s->atime, k.atime_ns = (uint32_t)s->atime_ns;
    k.mtime = (uint32_t)s->mtime, k.mtime_ns = (uint32_t)s->mtime_ns;
    k.ctime = (uint32_t)s->ctime, k.ctime_ns = (uint32_t)s->ctime_ns;
    return copy_to_user(out, &k, sizeof k);
}

static long stat_out(unsigned long out, const struct linux_stat *s)
{
    if (current->sys_nr == __NR_stat || current->sys_nr == __NR_lstat || current->sys_nr == __NR_fstat)
        return stat_out_old(out, s);
    struct stat64_k k;
    memset(&k, 0, sizeof k);
    k.dev = (__typeof__(k.dev))s->dev;
    k.ino = ino_out(s->ino);
#ifndef ARCH_OWN_STAT64
    k.ino32 = (uint32_t)ino_out(s->ino);
#endif
    k.mode = s->mode;
    k.nlink = (uint32_t)s->nlink;
    k.uid = s->uid;
    k.gid = s->gid;
    k.rdev = (__typeof__(k.rdev))s->rdev;
    k.size = s->size;
    k.blksize = (uint32_t)s->blksize;
    k.blocks = (uint64_t)s->blocks;
    k.atime = (uint32_t)s->atime, k.atime_ns = (uint32_t)s->atime_ns;
    k.mtime = (uint32_t)s->mtime, k.mtime_ns = (uint32_t)s->mtime_ns;
    k.ctime = (uint32_t)s->ctime, k.ctime_ns = (uint32_t)s->ctime_ns;
    return copy_to_user(out, &k, sizeof k);
}
#else
static long stat_out(unsigned long out, const struct linux_stat *s) { return copy_to_user(out, s, sizeof *s); }
#endif

static struct inode console_inode = { .ino = 0, .mode = S_IFCHR | 0620, .nlink = 1,
                                      .rdev = DEV_CONSOLE };
static struct inode pipe_inode = { .ino = 0, .mode = 0010600, .nlink = 1 };   /* S_IFIFO */
static struct inode sock_inode = { .ino = 0, .mode = 0140777, .nlink = 1 };   /* S_IFSOCK */
static struct inode anon_inode = { .ino = 0, .mode = 0600, .nlink = 1 };      /* no type, as Linux */

struct anon_own *file_own(struct file *f)
{
    return f->inode ? 0 : f->kind == FILE_PIPE ? pipe_own(f->pipe) : f->kind == FILE_SOCKET ? &f->sock->own : 0;
}

static long sys_fstat(long fd, unsigned long out)
{
    struct file *f = fd_get_raw(fd);
    if (!f)
        return -EBADF;
    struct linux_stat st;
    if (f->inode)
        fill_stat(f->inode, &st);
    else if (f->kind == FILE_CONSOLE || f->kind == FILE_PTM) {
        console_inode.rdev = f->kind == FILE_PTM ? DEV_PTMX : f->tty->rdev;
        fill_stat(&console_inode, &st);
    }
    else if (f->kind == FILE_PIPE) {
        fill_stat(&pipe_inode, &st);
        st.ino = pipe_id(f->pipe);      /* (as /proc/<pid>/fd names it) */
    } else if (f->kind == FILE_SOCKET) {
        fill_stat(&sock_inode, &st);
        st.ino = f->sock->id;
    } else
        fill_stat(&anon_inode, &st);
    struct anon_own *own = file_own(f);
    if (own)
        st.uid = own->uid, st.gid = own->gid, st.mode = (st.mode & S_IFMT) | own->mode;
    return stat_out(out, &st);
}

static long sys_fstatat(long dirfd, unsigned long path, unsigned long out, int flags)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH | 0x800))
        return -EINVAL;                 /* (0x800: AT_NO_AUTOMOUNT, Linux's vfs_fstatat) */
    if (!(path = user_path(path, 0)))
        return upath_err();
    if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH)) {
        if ((int)dirfd != AT_FDCWD)
            return sys_fstat(dirfd, out);
        path = (unsigned long)".";      /* "" from AT_FDCWD: the working directory, as Linux */
    }
    struct path dir;
    struct inode *ip;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    r = (flags & AT_SYMLINK_NOFOLLOW) ? fs_lookup_nofollow(dir, (const char *)path, &ip)
                                      : fs_lookup(dir, (const char *)path, &ip);
    if (r < 0)
        return r;
    struct linux_stat st;
    fill_stat(ip, &st);
    return stat_out(out, &st);
}

/* name_to_handle_at, open_by_handle_at: a file named by a handle rather
   than a path (systemd compares files and mounts by them). The handle:
   the inode number and the filesystem's device, 16 bytes, type
   HANDLE_TYPE. Opening one looks through what of the mount's tree is in
   memory (all of a tmpfs; on a disk filesystem the inodes looked up
   since they were read in): a file not there is ESTALE, as Linux's for a
   file gone. */
#define HANDLE_TYPE     0x52            /* (ours; Linux's are its filesystems') */
#define HANDLE_BYTES    16
/* on cgroup2, Linux's kernfs handle: 8 bytes, the cgroup's id (its
   directory's inode number), type FILEID_KERNFS: systemd takes a cgroup's
   id from it (cg_path_get_cgroupid), and asks with room for 8 only */
#define HANDLE_KERNFS   0xfe

static int on_cgroupfs(struct inode *ip)
{
    struct inode *cr = cgroup_mount_root();
    return cr && ip->dev == cr->dev;
}
#define AT_HANDLE_FID   0x200
#define AT_HANDLE_MNT_ID_UNIQUE 0x001
#define AT_SYMLINK_FOLLOW 0x400

static long sys_name_to_handle_at(long dirfd, unsigned long path, unsigned long handle, unsigned long mnt_out,
                                  int flags)
{
    if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_FOLLOW | AT_HANDLE_FID | AT_HANDLE_MNT_ID_UNIQUE))
        return -EINVAL;
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path at;
    if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH) && (int)dirfd == AT_FDCWD) {
        at = current->cwd;              /* ("" from AT_FDCWD: the working directory) */
    } else if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH)) {
        struct file *f = fd_get_raw(dirfd);
        if (!f)
            return -EBADF;
        if (!f->inode)
            return -EOPNOTSUPP;         /* (a pipe, a socket: no filesystem) */
        at = (struct path){ f->mnt, f->inode };
    } else {
        struct path dir;
        int r = at_dir(dirfd, path, &dir);
        if (r < 0)
            return r;
        r = (flags & AT_SYMLINK_FOLLOW) ? fs_lookup_path(dir, (const char *)path, &at)
                                        : fs_lookup_path_nofollow(dir, (const char *)path, &at);
        if (r < 0)
            return r;
    }
    uint32_t want;
    if (copy_from_user(&want, handle, 4) < 0)
        return -EFAULT;
    if (want > 128)
        return -EINVAL;                 /* (MAX_HANDLE_SZ) */
    /* the mount's id first: it is told with EOVERFLOW too, and a bad place
       for it is EFAULT whatever else is wrong, as Linux */
    int root, id = mount_id_of(at, &root);
    uint64_t uid64 = (uint64_t)id;
    if (flags & AT_HANDLE_MNT_ID_UNIQUE ? copy_to_user(mnt_out, &uid64, 8) : copy_to_user(mnt_out, &id, 4))
        return -EFAULT;
    uint32_t hb = on_cgroupfs(at.ip) ? 8 : HANDLE_BYTES;
    if (want < hb) {
        if (copy_to_user(handle, &hb, 4) < 0)
            return -EFAULT;
        return -EOVERFLOW;              /* (the size it needs, told) */
    }
    uint8_t h[8 + HANDLE_BYTES];
    int32_t type = hb == 8 ? HANDLE_KERNFS : HANDLE_TYPE;
    uint64_t ino = at.ip->ino, dev = at.ip->dev;
    memcpy(h, &hb, 4);
    memcpy(h + 4, &type, 4);
    memcpy(h + 8, &ino, 8);
    memcpy(h + 16, &dev, 8);
    return copy_to_user(handle, h, 8 + hb) < 0 ? -EFAULT : 0;
}

static struct inode *find_ino(struct inode *dir, uint64_t ino, uint32_t dev, int depth)
{
    if (dir->ino == ino && dir->dev == dev)
        return dir;
    if ((dir->mode & S_IFMT) != S_IFDIR || depth > 40)
        return 0;
    for (struct dentry *d = dir->children; d; d = d->next) {
        if (!d->inode)
            continue;
        if (d->inode->ino == ino && d->inode->dev == dev)
            return d->inode;
        if ((d->inode->mode & S_IFMT) == S_IFDIR) {
            struct inode *f = find_ino(d->inode, ino, dev, depth + 1);
            if (f)
                return f;
        }
    }
    return 0;
}

static long sys_open_by_handle_at(long mount_fd, unsigned long handle, int flags)
{
    if (!capable(CAP_DAC_READ_SEARCH))
        return -EPERM;
    uint8_t h[8 + HANDLE_BYTES];
    if (copy_from_user(h, handle, 8) < 0)
        return -EFAULT;
    uint32_t hb;
    int32_t type;
    memcpy(&hb, h, 4);
    memcpy(&type, h + 4, 4);
    int kernfs = hb == 8 && type == HANDLE_KERNFS;
    if (!kernfs && (hb != HANDLE_BYTES || type != HANDLE_TYPE))
        return hb > 128 || hb == 0 ? -EINVAL : -ESTALE;
    if (copy_from_user(h + 8, handle + 8, hb) < 0)
        return -EFAULT;
    uint64_t ino, dev = 0;
    memcpy(&ino, h + 8, 8);
    if (!kernfs)
        memcpy(&dev, h + 16, 8);
    struct path m;
    if (mount_fd == AT_FDCWD) {
        m = current->cwd;
    } else {
        struct file *f = fd_get_raw(mount_fd);
        if (!f)
            return -EBADF;
        if (!f->inode)
            return -EINVAL;
        m = (struct path){ f->mnt, f->inode };
    }
    struct mount *mt = m.mnt ? m.mnt : mount_find(m.ip);
    struct inode *root = mount_root_inode(mt);
    if (kernfs && root && on_cgroupfs(root))
        dev = root->dev;                /* (a cgroup id: the mount's own filesystem) */
    struct inode *ip = root && root->dev == (uint32_t)dev ? find_ino(root, ino, (uint32_t)dev, 0) : 0;
    if (!ip)
        return -ESTALE;
    struct path at = { mt, ip };
    if (flags & O_PATH) {
        struct file *f = file_open_path(ip, flags & (O_DIRECTORY | O_NOFOLLOW));
        if (!f)
            return -ENOMEM;
        mount_hold(f->mnt = mt);
        int fd = fd_install(f, 0, flags & O_CLOEXEC);
        if (fd < 0)
            file_close(f);
        return fd;
    }
    if ((ip->mode & S_IFMT) == S_IFLNK)
        return -ELOOP;
    if (flags & O_CREAT)
        return -EINVAL;
    return open_found(at, flags, 0);
}

/* statx: the same facts as stat, in struct statx (256 bytes) */
static long sys_statx(long dirfd, unsigned long path, int flags, uint32_t mask, unsigned long out)
{
    /* (AT_NO_AUTOMOUNT 0x800, AT_STATX_FORCE_SYNC 0x2000 or DONT_SYNC
       0x4000, not both; the mask's top bit is reserved) */
    if ((flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH | 0x6800)) || (flags & 0x6000) == 0x6000 || mask >> 31)
        return -EINVAL;
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct linux_stat st;
    struct inode *ip = 0;
    struct path at = { 0, 0 };          /* where it is, for its mount */
    uint64_t anon_ino = 0;              /* a pipe's or socket's number, as fstat gives */
    struct anon_own *own = 0;
    if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH) && (int)dirfd == AT_FDCWD) {
        at = current->cwd;              /* "" from AT_FDCWD: the working directory, as Linux (systemd's path_pick) */
        ip = at.ip;
    } else if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH)) {
        struct file *f = fd_get_raw(dirfd);
        if (!f)
            return -EBADF;
        if (f->inode)
            at = (struct path){ f->mnt, f->inode };
        if (!f->inode && f->kind == FILE_PIPE)
            anon_ino = pipe_id(f->pipe);
        else if (!f->inode && f->kind == FILE_SOCKET)
            anon_ino = f->sock->id;
        own = file_own(f);
        if (f->kind == FILE_CONSOLE || f->kind == FILE_PTM)
            console_inode.rdev = f->kind == FILE_PTM ? DEV_PTMX : f->tty->rdev;
        ip = f->inode ? f->inode :
             (f->kind == FILE_CONSOLE || f->kind == FILE_PTM) ? &console_inode :
             f->kind == FILE_PIPE ? &pipe_inode : f->kind == FILE_SOCKET ? &sock_inode :
             &anon_inode;
    } else {
        struct path dir;
        int r = at_dir(dirfd, path, &dir);
        if (r < 0)
            return r;
        r = (flags & AT_SYMLINK_NOFOLLOW) ? fs_lookup_path_nofollow(dir, (const char *)path, &at)
                                          : fs_lookup_path(dir, (const char *)path, &at);
        if (r < 0)
            return r;
        ip = at.ip;
    }
    fill_stat(ip, &st);
    int mnt_root = 0, mnt_id = at.ip ? mount_id_of(at, &mnt_root) : 0;
    if (anon_ino)
        st.ino = anon_ino;
    if (own)
        st.uid = own->uid, st.gid = own->gid, st.mode = (st.mode & S_IFMT) | own->mode;
    uint8_t b[256];
    memset(b, 0, 256);
    *(uint32_t *)(b + 0) = 0x7FF | (mnt_id ? 0x1000 : 0);  /* STATX_BASIC_STATS, STATX_MNT_ID */
    *(uint32_t *)(b + 4) = (uint32_t)st.blksize;
    *(uint64_t *)(b + 8) = mnt_root ? 0x2000 : 0;    /* stx_attributes: STATX_ATTR_MOUNT_ROOT */
    *(uint32_t *)(b + 16) = (uint32_t)st.nlink;
    *(uint32_t *)(b + 20) = st.uid;
    *(uint32_t *)(b + 24) = st.gid;
    *(uint64_t *)(b + 56) = 0x2000;                  /* stx_attributes_mask: what we can say */
    *(uint64_t *)(b + 144) = (uint64_t)mnt_id;       /* stx_mnt_id */
    *(uint16_t *)(b + 28) = (uint16_t)st.mode;
    *(uint64_t *)(b + 32) = ino_out(st.ino);
    *(uint64_t *)(b + 40) = (uint64_t)st.size;
    *(uint64_t *)(b + 48) = (uint64_t)st.blocks;
    *(int64_t *)(b + 64) = (int64_t)st.atime;
    *(uint32_t *)(b + 72) = (uint32_t)st.atime_ns;
    *(int64_t *)(b + 96) = (int64_t)st.ctime;
    *(uint32_t *)(b + 104) = (uint32_t)st.ctime_ns;
    *(int64_t *)(b + 112) = (int64_t)st.mtime;
    *(uint32_t *)(b + 120) = (uint32_t)st.mtime_ns;
    *(uint32_t *)(b + 128) = DEV_MAJOR(st.rdev);
    *(uint32_t *)(b + 132) = DEV_MINOR(st.rdev);
    *(uint32_t *)(b + 136) = DEV_MAJOR(st.dev);      /* the filesystem's device */
    *(uint32_t *)(b + 140) = DEV_MINOR(st.dev);
    return copy_to_user(out, b, sizeof b);
}

/* access: checked with the real ids, as a set-id program asks it, and
   with the capabilities they have: a real root's permitted ones, none for
   anyone else (unless SECBIT_NO_SETUID_FIXUP), as Linux */
static long sys_faccessat(long dirfd, unsigned long path, int mode, int flags)
{
    if ((flags & ~(0x200 | AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) || (mode & ~7))
        return -EINVAL;                 /* (mode: F_OK, or R_OK | W_OK | X_OK) */
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct inode *self = 0;             /* AT_EMPTY_PATH: the descriptor's own file */
    struct path at = { 0, 0 };          /* (and where it is: a read-only mount's EROFS) */
    if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH) && (int)dirfd == AT_FDCWD) {
        at = current->cwd;              /* ("" from AT_FDCWD: the working directory) */
        self = at.ip;
    } else if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH)) {
        struct file *f = fd_get_raw(dirfd);
        if (!f)
            return -EBADF;
        if (!f->inode)
            return 0;                   /* (a pipe, a socket: its owner's, as Linux's anon inodes) */
        self = f->inode;
        at = (struct path){ f->mnt, f->inode };
    }
    struct proc *p = current;
    uint32_t fsuid = p->fsuid, fsgid = p->fsgid;
    uint64_t cap_eff = p->cap_eff;
    if (!(flags & 0x200)) {             /* AT_EACCESS: the effective ids */
        p->fsuid = p->uid;
        p->fsgid = p->gid;
        if (!(p->securebits & 0x04))    /* SECBIT_NO_SETUID_FIXUP */
            p->cap_eff = p->uid == 0 ? p->cap_perm : 0;
    }
    struct path dir;
    struct inode *ip = self;
    int r = self ? 0 : at_dir(dirfd, path, &dir);
    if (r == 0 && !self) {
        r = (flags & AT_SYMLINK_NOFOLLOW) ? fs_lookup_path_nofollow(dir, (const char *)path, &at)
                                          : fs_lookup_path(dir, (const char *)path, &at);
        ip = at.ip;
    }
    /* W_OK on a read-only mount: EROFS, before the permissions (Linux's
       inode_permission); a device, FIFO or socket stays writable there */
    uint32_t t = ip ? ip->mode & S_IFMT : 0;
    if (r == 0 && (mode & 2) && (t == S_IFREG || t == S_IFDIR || t == S_IFLNK))
        r = mount_writable(at);
    if (r == 0 && (mode & 7))
        r = may(ip, mode & 7);
    p->fsuid = fsuid;
    p->fsgid = fsgid;
    p->cap_eff = cap_eff;
    return r;
}

struct linux_dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[];
};

static uint8_t dirent_type(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFDIR: return 4;
    case S_IFREG: return 8;
    case S_IFLNK: return 10;
    case S_IFCHR: return 2;
    case S_IFSOCK: return 12;
    case S_IFIFO: return 1;
    }
    return 0;
}

static long getdents_dyn(struct file *f, char *buf, uint64_t n)
{
    struct inode *dir = f->inode;
    uint64_t pos = 0;
    for (;;) {
        char name[256];                 /* (NAME_MAX and its NUL: a name of 64 or more was cut) */
        uint64_t ino, next = f->off + 1;
        uint32_t mode;
        if (f->off == 0) {
            name[0] = '.', name[1] = 0, ino = dir->ino, mode = S_IFDIR;
        } else if (f->off == 1) {
            /* (a mounted ext root has no parent here: its own, as on Linux) */
            name[0] = name[1] = '.', name[2] = 0, mode = S_IFDIR;
            ino = dir->parent ? dir->parent->ino : dir->ino;
        } else if (dir->dyn_next) {
            next = f->off - 2;
            int r = dir->dyn_next(f, &next, name, sizeof name, &ino, &mode);
            if (r < 0 && pos == 0)
                return r;
            if (r <= 0)
                break;
            next += 2;
        } else if (dir->dyn_list(dir, f->off - 2, name, sizeof name, &ino, &mode) < 0) {
            break;
        }
        size_t len = strlen(name);
        uint64_t reclen = (sizeof(struct linux_dirent64) + len + 1 + 7) & ~7UL;
        if (pos + reclen > n) {
            if (pos == 0)
                return -EINVAL;
            break;
        }
        struct linux_dirent64 *e = (struct linux_dirent64 *)(buf + pos);
        memset(e, 0, reclen);              /* (the padding too: kernel heap otherwise) */
        e->d_ino = ino_out(ino);
        e->d_off = (int64_t)next;
        e->d_reclen = (uint16_t)reclen;
        e->d_type = dirent_type(mode);
        memcpy(e->d_name, name, len + 1);
        pos += reclen;
        f->off = next;
    }
    return (long)pos;
}

/* f->off: 0 is ".", 1 is "..", 2 the first child, and from there the cookie
   of the last child given: the ones below it are still to come. (It was a
   count of entries: with some unlinked between two reads, as rm -r does,
   as many others were passed over.)
   Into a kernel buffer: the walk of the children does not sleep in a user
   write (ticket 0023) */
static long getdents_k(struct file *f, char *buf, uint64_t n)
{
    struct inode *dir = f->inode;
    if (dir->dyn_list || dir->dyn_next)
        return getdents_dyn(f, buf, n);
    if (dir->nlink == 0)
        return -ENOENT;                 /* (removed while open: nothing, not even "." and "..") */
    struct dentry *d = dir->children;
    uint64_t pos = 0;
    char vname[16];
    for (;;) {
        const char *name;
        struct inode *ip;
        if (f->off == 0) {
            name = ".";
            ip = dir;
        } else if (f->off == 1) {
            name = "..";
            ip = dir->parent;
        } else if (d) {
            name = procfs_list_name(dir, d->name, vname, sizeof vname);
            ip = d->inode;
            if (ip->hidden || !name || (f->off > 2 && d->cookie >= f->off)) {
                d = d->next;
                continue;
            }
        } else {
            break;
        }
        size_t len = strlen(name);
        uint64_t reclen = (sizeof(struct linux_dirent64) + len + 1 + 7) & ~7UL;
        if (pos + reclen > n) {
            if (pos == 0)
                return -EINVAL;
            break;
        }
        struct linux_dirent64 *e = (struct linux_dirent64 *)(buf + pos);
        memset(e, 0, reclen);              /* (the padding too: kernel heap otherwise) */
        e->d_ino = ino_out(ip->ino);
        uint64_t next = f->off < 2 ? f->off + 1 : d->cookie;
        e->d_off = (int64_t)next;
        e->d_reclen = (uint16_t)reclen;
        e->d_type = dirent_type(ip->mode);
        memcpy(e->d_name, name, len + 1);
        pos += reclen;
        if (f->off >= 2)
            d = d->next;
        f->off = next;
    }
    return (long)pos;
}

static void dirents_old(char *buf, uint64_t r);

/* getdents64, or (old) getdents: as many records as a kernel buffer of at
   most 64 KiB holds (a record is far smaller), then copied out once */
static long do_getdents(long fd, unsigned long buf, uint64_t n, int old)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE || (f->inode->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    uint64_t kn = n < 65536 ? n : 65536;
    char *k = kmalloc(kn ? kn : 1);
    if (!k)
        return -ENOMEM;
    uint64_t off = f->off;
    long r = getdents_k(f, k, kn);
    if (r > 0 && old)
        dirents_old(k, (uint64_t)r);
    if (r > 0 && copy_to_user(buf, k, (uint64_t)r)) {
        f->off = off;                   /* (none was read) */
        r = -EFAULT;
    }
    kfree(k);
    return r;
}

static long sys_getdents64(long fd, unsigned long buf, uint64_t n)
{
    return do_getdents(fd, buf, n, 0);
}

static long sys_mkdirat(long dirfd, unsigned long path, uint32_t mode)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path dir;
    struct inode *ip;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    /* "dir/": the trailing slashes name the same directory (trimmed in
       place: the path is this thread's own kernel copy, from user_path) */
    char *name = (char *)(unsigned long)path;
    size_t n = strlen(name);
    while (n > 1 && name[n - 1] == '/')
        name[--n] = 0;
    if (n == 1 && name[0] == '/')
        return -EEXIST;
    if ((r = landlock_parent(dir, name, LL_MAKE_DIR)) < 0)
        return r;
    return fs_create(dir, name, S_IFDIR | (mode & 07777) | S_UMASK, &ip);
}

static long sys_unlinkat(long dirfd, unsigned long path, int flags)
{
    if (flags & ~AT_REMOVEDIR)
        return -EINVAL;
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path dir;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    if ((r = landlock_parent(dir, (const char *)path, (flags & AT_REMOVEDIR) ? LL_REMOVE_DIR : LL_REMOVE_FILE)) < 0)
        return r;
    if (flags & AT_REMOVEDIR)
        return fs_rmdir(dir, (const char *)path);
    return fs_unlink(dir, (const char *)path);
}

/* chmod: the owner or root; a non-root owner outside the file's group
   cannot set its set-gid bit */
static long do_chmod(struct path p, uint32_t mode)
{
    struct inode *ip = p.ip;
    int r = mount_writable(p);
    if (r < 0)
        return r;
    if (!owner_or_root(ip) || procfs_locked(ip))
        return -EPERM;                  /* (/proc: the kernel's modes) */
    if (!capable(CAP_FSETID) && !in_group(ip->gid))
        mode &= ~(uint32_t)S_ISGID;
    ip->mode = (ip->mode & S_IFMT) | (mode & 07777);
    if (ip->hidden && ip->fifo)         /* (/proc/self/fd/N, /dev/stdout: the pipe itself) */
        pipe_own(ip->fifo)->mode = mode & 07777;
    acl_chmod(ip);
    fs_changed(ip);
    return 0;
}

static long sys_chmod(unsigned long path, uint32_t mode)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path p;
    int r = fs_lookup_path(current->cwd, (const char *)path, &p);
    if (r < 0)
        return r;
    return do_chmod(p, mode);
}

static long sys_fchmod(long fd, uint32_t mode)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    struct anon_own *own = file_own(f);
    if (own) {                          /* (conmon: a socket's before the bind, for the name it makes) */
        if (current->fsuid != own->uid && !capable(CAP_FOWNER))
            return -EPERM;
        own->mode = mode & (!capable(CAP_FSETID) && !in_group(own->gid) ? 05777 : 07777);
        return 0;
    }
    if (!f->inode)
        return -EPERM;
    return do_chmod((struct path){ f->mnt, f->inode }, mode);
}

/* a pipe or socket with no name given to another (runc and containerd do so
   with a container's output): by chown's rules */
static long own_chown(struct anon_own *o, uint32_t uid, uint32_t gid)
{
    if (!capable(CAP_CHOWN) &&
        ((uid != 0xFFFFFFFFu && uid != o->uid) || (gid != 0xFFFFFFFFu && current->fsuid != o->uid) ||
         (gid != 0xFFFFFFFFu && gid != o->gid && !in_group(gid))))
        return -EPERM;
    if (uid != 0xFFFFFFFFu)
        o->uid = uid;
    if (gid != 0xFFFFFFFFu)
        o->gid = gid;
    return 0;
}

/* chown: changing the owner takes root; the owner may change the group
   to one of its own. A regular file loses its set-id bits. */
static long sys_fchownat(long dirfd, unsigned long path, uint32_t uid, uint32_t gid, int flags, long fd)
{
    struct path p;
    if (fd >= 0) {
        struct file *f = fd_get(fd);
        if (!f)
            return -EBADF;
        if (file_own(f))
            return own_chown(file_own(f), uid, gid);
        if (!f->inode)
            return -EPERM;
        p = (struct path){ f->mnt, f->inode };
    } else {
        if (!(path = user_path(path, 0)))
            return upath_err();
        struct path dir;
        if (!*(const char *)path && (flags & AT_EMPTY_PATH) && dirfd != AT_FDCWD) {
            /* the descriptor's own file, of any kind, O_PATH too (systemd's
               executor and tmpfiles chown through one) */
            struct file *f = fd_get_raw(dirfd);
            if (!f)
                return -EBADF;
            if (file_own(f))
                return own_chown(file_own(f), uid, gid);
            if (!f->inode)
                return -EPERM;
            dir = (struct path){ f->mnt, f->inode };
        } else {
            int r = at_dir(dirfd, path, &dir);
            if (r < 0)
                return r;
        }
        if (!*(const char *)path && (flags & AT_EMPTY_PATH)) {
            p = dir;
        } else {
            int r;
            r = (flags & AT_SYMLINK_NOFOLLOW) ? fs_lookup_path_nofollow(dir, (const char *)path, &p)
                                              : fs_lookup_path(dir, (const char *)path, &p);
            if (r < 0)
                return r;
        }
    }
    struct inode *ip = p.ip;
    int wr = mount_writable(p);
    if (wr < 0)
        return wr;
    if (procfs_locked(ip))
        return -EPERM;
    int set_uid = uid != 0xFFFFFFFFu && uid != ip->uid;
    int set_gid = gid != 0xFFFFFFFFu && gid != ip->gid;
    if (!capable(CAP_CHOWN)) {
        if (set_uid || ((set_gid || gid != 0xFFFFFFFFu) && current->fsuid != ip->uid) ||
            (set_gid && !in_group(gid)))
            return -EPERM;
    }
    if (uid != 0xFFFFFFFFu)
        ip->uid = uid;
    if (gid != 0xFFFFFFFFu)
        ip->gid = gid;
    if ((ip->mode & S_IFMT) != S_IFDIR && (uid != 0xFFFFFFFFu || gid != 0xFFFFFFFFu)) {
        ip->mode &= ~(uint32_t)(S_ISUID | ((ip->mode & 010) ? S_ISGID : 0));
        file_kill_privs(ip, 1);         /* (and its file capabilities) */
    }
    if (ip->hidden && ip->fifo)
        pipe_own(ip->fifo)->uid = ip->uid, pipe_own(ip->fifo)->gid = ip->gid;
    fs_changed(ip);
    return 0;
}

static long sys_ftruncate(long fd, int64_t size)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE || (f->inode->mode & S_IFMT) != S_IFREG ||
        (f->flags & O_ACCMODE) == 0)
        return -EINVAL;
    if (size < 0)
        return -EINVAL;
    if (f->ll_notrunc)
        return -EACCES;                 /* (opened where Landlock denies truncate) */
    if ((uint64_t)size > f->inode->size && !fsize_ok((uint64_t)size))
        return -EFBIG;
    file_kill_privs(f->inode, 0);
    int r = fs_truncate(f->inode, (uint64_t)size);
    if (r == 0)
        fsn_inode(f->inode, FSN_MODIFY);
    return r;
}

static long sys_getcwd(unsigned long buf, uint64_t n)
{
    if (fs_removed(current->cwd))
        return -ENOENT;
    uint64_t kn = n < PATH_MAX ? n : PATH_MAX;
    char *k = kmalloc(kn ? kn : 1);
    if (!k)
        return -ENOMEM;
    long r = fs_path(current->cwd, k, kn);
    if (r == -ERANGE && n >= PATH_MAX)
        r = -ENAMETOOLONG;              /* (longer than any buffer) */
    if (r > 0 && copy_to_user(buf, k, (uint64_t)r))
        r = -EFAULT;
    kfree(k);
    return r;
}

static long sys_chdir(unsigned long path)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path p;
    int r = fs_lookup_path(current->cwd, (const char *)path, &p);
    if (r < 0)
        return r;
    if ((p.ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if ((r = may(p.ip, 1)) < 0)         /* search permission */
        return r;
    fs_set_cwd(p);
    return 0;
}

static long sys_fchdir(long fd)
{
    struct file *f = fd_get_raw(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE || !f->inode || (f->inode->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    int r = may(f->inode, 1);           /* search permission */
    if (r < 0)
        return r;
    struct path p = current->cwd;
    p.mnt = f->mnt ? f->mnt : mount_find(f->inode);
    p.ip = f->inode;
    fs_set_cwd(p);
    return 0;
}

static long sys_dup2(long oldfd, long newfd)
{
    struct file *f = fd_get_raw(oldfd);
    if (!f || newfd < 0 || newfd >= fd_limit())
        return -EBADF;
    if (oldfd == newfd)
        return newfd;
    struct fdtable *t = current->fdt;
    if (fdtab_grow(t, (int)newfd) < 0)
        return -ENOMEM;
    if (t->reserved[newfd])
        return -EBUSY;                  /* (Linux's: a number promised, not yet filled) */
    struct file *was = t->files[newfd];
    t->files[newfd] = file_dup(f);
    t->cloexec[newfd] = 0;
    if (was) {
        close_lingers(was);
        file_close(was);                /* (last: it may sleep, and the table change meanwhile) */
    }
    return newfd;
}

/* a pipe end's O_ASYNC, owner and signal, told to the pipe (it sends
   SIGIO itself: pipe.c) */
static void pipe_async_of(struct file *f)
{
    if (f->kind == FILE_PIPE && f->pipe)
        pipe_async(f->pipe, (f->flags & 3) != 0, (f->flags & O_ASYNC) ? f->owner : 0, f->sigio);
}

static long sys_fcntl(long fd, int cmd, uint64_t arg)
{
    struct file *f = fd_get_raw(fd);
    if (!f)
        return -EBADF;
    switch (cmd) {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC: {
        if (arg >= (uint64_t)fd_limit())
            return -EINVAL;
        int nfd = fd_install(f, (int)arg, cmd == F_DUPFD_CLOEXEC);
        if (nfd >= 0)
            file_dup(f);
        return nfd;
    }
    case F_GETFD:
        return current->fdt->cloexec[fd];
    case F_SETFD:
        current->fdt->cloexec[fd] = (uint8_t)(arg & 1);
        return 0;
    case F_GETFL:
        return f->flags;
    case F_SETFL:
        /* the boot console is one open file shared by init's descendants,
           as on Linux, so this reaches all of them */
        f->flags = (f->flags & ~(O_APPEND | O_NONBLOCK | O_ASYNC)) | ((int)arg & (O_APPEND | O_NONBLOCK | O_ASYNC));
        if (f->sock)                    /* (SIGIO for sockets and pipes: elsewhere the flag is kept, no signal) */
            f->sock->async = !!(f->flags & O_ASYNC);
        pipe_async_of(f);
        return 0;
    case 8:                             /* F_SETOWN: a pid, or minus a process group */
    case 9:                             /* F_GETOWN */
        if (cmd == 9)
            return f->owner > 0 ? pid_vnr(f->owner) : f->owner;
        if ((int)arg > 0) {             /* (an int: a libc may not sign-extend it) */
            struct proc *o = proc_find_user((int)arg);
            if (!o)
                return -ESRCH;
            f->owner = o->pid;          /* (kept as the kernel's pid: SIGIO finds it) */
        } else
            f->owner = (int)arg;
        if (f->sock)
            f->sock->owner = f->owner;
        pipe_async_of(f);
        return 0;
    case 10:                            /* F_SETSIG: the signal O_ASYNC sends (0: SIGIO) */
        if (arg > 64)
            return -EINVAL;
        f->sigio = (int)arg;
        if (f->sock)
            f->sock->sigio = f->sigio;
        pipe_async_of(f);
        return 0;
    case 11:                            /* F_GETSIG */
        return f->sigio;
    case 15:                            /* F_SETOWN_EX: { type, pid } (glibc's F_GETOWN is F_GETOWN_EX) */
    case 16: {                          /* F_GETOWN_EX */
        int32_t ex[2];
        if (cmd == 16) {
            /* (a thread owner, F_OWNER_TID 0, is kept as its process) */
            ex[0] = f->owner < 0 ? 2 : 1;       /* F_OWNER_PGRP, F_OWNER_PID */
            ex[1] = f->owner < 0 ? -f->owner : f->owner ? pid_vnr(f->owner) : 0;
            return copy_to_user(arg, ex, sizeof ex) ? -EFAULT : 0;
        }
        if (copy_from_user(ex, arg, sizeof ex))
            return -EFAULT;
        if (ex[0] < 0 || ex[0] > 2 || ex[1] < 0)
            return -EINVAL;
        if (ex[0] == 2)
            return sys_fcntl(fd, 8, (uint64_t)(int64_t)-ex[1]);
        return sys_fcntl(fd, 8, (uint64_t)ex[1]);
    }
    case 1024:                          /* F_SETLEASE (fs/lock.c) */
        return lease_set(f, (long)(int)arg);
    case 1025:                          /* F_GETLEASE */
        return lease_get(f);
    case 1031:                          /* F_SETPIPE_SZ */
    case 1032:                          /* F_GETPIPE_SZ */
        if (f->kind != FILE_PIPE)
            return -EBADF;
        return pipe_size(f->pipe, cmd == 1031, arg);
    case 1033:                          /* F_ADD_SEALS: a memfd's */
    case 1034: {                        /* F_GET_SEALS */
        struct inode *ip = f->kind == FILE_INODE ? f->inode : 0;
        if (!ip || !ip->memfd)
            return -EINVAL;
        if (cmd == 1034)
            return ip->seals;
        if (arg & ~(uint64_t)0x3f)
            return -EINVAL;
        if ((f->flags & O_ACCMODE) == 0 || (ip->seals & F_SEAL_SEAL))
            return -EPERM;
        if ((arg & F_SEAL_WRITE) && uvm_mapped_writable(ip))
            return -EBUSY;              /* (a writable mapping would write on) */
        ip->seals |= (uint32_t)arg;
        return 0;
    }
#ifdef USER_ILP32
    case 12: case 13: case 14:          /* F_GETLK64, F_SETLK64, F_SETLKW64: the 64-bit struct flock */
#endif
    case 5: case 6: case 7:             /* F_GETLK, F_SETLK, F_SETLKW */
    case 36: case 37: case 38: {        /* F_OFD_GETLK, F_OFD_SETLK, F_OFD_SETLKW */
        long r = lock_fcntl(f, cmd, arg);
        /* a close of fd while it waited (or read the flock) dropped the
           process's locks on the file: the new one goes too, as on Linux */
        if (r == 0 && (cmd == 6 || cmd == 7 || cmd == 13 || cmd == 14) && fd_peek(fd) != f)
            lock_close_fd(f);
        return r;
    }
    }
    return -EINVAL;
}

/* FS_IOC_FIEMAP: where a file's bytes are on its device (filefrag,
   systemd's hibernation offset, bootloaders' installers), in pieces of
   FIEMAP_CHUNK. FIBMAP, the old way: EINVAL (as a filesystem without it) */
#define FS_IOC_FIEMAP        0xC020660Bu
#define FIBMAP               1
#define FIEMAP_FLAG_SYNC     1u
#define FIEMAP_EXTENT_LAST   1u
#define FIEMAP_CHUNK         64
#define EBADR                53

struct fiemap_k {
    uint64_t start, length;
    uint32_t flags, mapped, count, reserved;
};

struct fiemap_extent_k {
    uint64_t logical, physical, length, reserved64[2];
    uint32_t flags, reserved[3];
};

/* FITRIM (fstrim): root's; the range's len comes back as the bytes told */
static long file_trim(struct inode *ip, unsigned long arg)
{
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (!ip->ops || !ip->ops->trim)
        return -EOPNOTSUPP;
    uint64_t r[3];
    if (copy_from_user(r, arg, sizeof r) < 0)
        return -EFAULT;
    if (r[1] < 512)
        return -EINVAL;
    long n = ip->ops->trim(ip, r[0], r[1], r[2]);
    if (n < 0)
        return n;
    r[1] = (uint64_t)n;
    return copy_to_user(arg, r, sizeof r) < 0 ? -EFAULT : 0;
}

/* EXT4_IOC_RESIZE_FS (resize2fs, systemd-growfs): the new size in the
   filesystem's blocks; CAP_SYS_RESOURCE, as Linux */
#define EXT4_IOC_RESIZE_FS 0x40086610u
static long file_resize(struct inode *ip, unsigned long arg)
{
    if (!capable(CAP_SYS_RESOURCE))
        return -EPERM;
    if (!ip->ops || !ip->ops->resize)
        return -ENOTTY;
    uint64_t n;
    if (copy_from_user(&n, arg, sizeof n) < 0)
        return -EFAULT;
    return ip->ops->resize(ip, n);
}

static long file_fiemap(struct inode *ip, uint64_t req, unsigned long arg)
{
    if (req == FIBMAP)
        return -EINVAL;                 /* (none: filefrag and the rest take FIEMAP) */
    if (!ip->ops || !ip->ops->fiemap)
        return -EOPNOTSUPP;
    struct fs_extent *e = kmalloc(FIEMAP_CHUNK * sizeof *e);
    if (!e)
        return -ENOMEM;
    int last;
    struct fiemap_k fm;
    long r = copy_from_user(&fm, arg, sizeof fm);
    if (!r && (fm.flags & ~FIEMAP_FLAG_SYNC)) {
        fm.flags &= ~FIEMAP_FLAG_SYNC;  /* (the ones not taken: XATTR, CACHE) */
        r = copy_to_user(arg, &fm, sizeof fm);
        r = r ? r : -EBADR;
    }
    if (!r && fm.length == 0)
        r = -EINVAL;
    uint32_t got = 0;
    uint64_t at = fm.start, end = fm.start + fm.length < fm.start ? ~0ull : fm.start + fm.length;
    while (!r && at < end) {
        uint32_t want = fm.count ? (fm.count - got < FIEMAP_CHUNK ? fm.count - got : FIEMAP_CHUNK) : FIEMAP_CHUNK;
        if (fm.count && !want)
            break;
        long k = ip->ops->fiemap(ip, at, end - at, e, want, &last);
        if (k < 0) {
            r = k;
            break;
        }
        for (long i = 0; i < k && !r; i++) {
            if (fm.count) {
                struct fiemap_extent_k x;
                memset(&x, 0, sizeof x);
                x.logical = e[i].logical;
                x.physical = e[i].physical;
                x.length = e[i].length;
                x.flags = last && i == k - 1 ? FIEMAP_EXTENT_LAST : 0;
                r = copy_to_user(arg + sizeof fm + (uint64_t)got * sizeof x, &x, sizeof x);
            }
            got++;
        }
        if (k < (long)want || !k)
            break;
        at = e[k - 1].logical + e[k - 1].length;
    }
    kfree(e);
    if (r)
        return r;
    fm.mapped = got;
    return copy_to_user(arg + 16 + 4, &fm.mapped, 4);     /* (fm_mapped_extents) */
}

static long sys_ioctl(long fd, uint64_t req, unsigned long arg)
{
    uint32_t cmd = (uint32_t)req;       /* (the program's own number: what a device's server is told) */
#ifdef ARCH_OWN_ABI
    req = arch_ioctl(req);
#endif
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    switch (req) {
    case FIOCLEX:  current->fdt->cloexec[fd] = 1; return 0;
    case FIONCLEX: current->fdt->cloexec[fd] = 0; return 0;
    case FIONBIO: {
        int32_t on;
        if (get_user(on, arg))
            return -EFAULT;
        f->flags = on ? (f->flags | O_NONBLOCK) : (f->flags & ~O_NONBLOCK);
        return 0;
    }
    case FIOASYNC: {                    /* as F_SETFL's O_ASYNC (nginx: its channel to a worker) */
        int32_t on;
        if (get_user(on, arg))
            return -EFAULT;
        f->flags = on ? (f->flags | O_ASYNC) : (f->flags & ~O_ASYNC);
        if (f->sock)
            f->sock->async = !!on;
        pipe_async_of(f);
        return 0;
    }
    }
    if (f->ll_noioctl)
        return -EACCES;                 /* (Landlock ABI 5: the device's own ioctls; those above always go) */
    if (f->kind == FILE_INODE && ns_of_inode(f->inode))
        return ns_ioctl(f, req, arg);
    if (f->kind == FILE_PIPE && f->pipe && req == FIONREAD) {
        int32_t n = (int32_t)pipe_fill(f->pipe);    /* (either end, as Linux's pipe_ioctl) */
        return put_user(n, arg);
    }
    if (f->kind == FILE_INOTIFY && req == FIONREAD) {
        int32_t n = (int32_t)inotify_bytes(f);
        return put_user(n, arg);
    }
    if (f->kind == FILE_BLOCK && req == 0x1277)     /* BLKDISCARD: written, so opened for it */
        return (f->flags & O_ACCMODE) == 0 ? -EBADF : blkdev_discard(blk_find(f->inode->rdev), arg);
    if (f->kind == FILE_BLOCK)
        return blkdev_ioctl(blk_find(f->inode->rdev), req, arg);
    if (f->kind == FILE_RTC)
        return rtc_ioctl(req, arg);
    if (f->kind == FILE_RANDOM)
        return random_ioctl(req, arg);
    if (f->kind == FILE_FB)
        return fb_ioctl(req, arg);
    if (f->kind == FILE_EVDEV)
        return evdev_ioctl(f, req, arg);
    if (f->kind == FILE_UINPUT)
        return uinput_ioctl(f, req, arg);
    if (f->kind == FILE_DRI)
        return dri_ioctl(f, req, cmd, arg);
    if (f->kind == FILE_DRIHOST)
        return drihost_ioctl(f, req, arg);
    if (f->kind == FILE_USBFS)
        return usbfs_ioctl(f, req, arg);
    if (f->kind == FILE_FENCE || f->kind == FILE_DMABUF)
        return dribuf_ioctl(f, req, arg);
    if (f->kind == FILE_TUN)
        return tun_ioctl(f, req, arg);
    if (f->kind == FILE_SECCOMP)
        return seccomp_listener_ioctl(f, req, arg);
    if (f->kind == FILE_NTSYNC || f->kind == FILE_NTSYNC_OBJ)
        return ntsync_ioctl(f, req, arg);
    if (f->kind == FILE_KVM || f->kind == FILE_KVM_VM || f->kind == FILE_KVM_VCPU)
        return kvm_ioctl(f, req, arg);
    if (f->kind == FILE_AUTOFS)
        return autofs_dev_ioctl(f, req, arg);
    if (f->kind == FILE_VFIO_CONT)
        return vfio_cont_ioctl(f, req, arg);
    if (f->kind == FILE_VFIO_GROUP)
        return vfio_group_ioctl(f, req, arg);
    if (f->kind == FILE_VFIO_DEV)
        return vfio_dev_ioctl(f, req, arg);
    if (f->kind == FILE_VFIO_PLAT)
        return vfio_plat_ioctl(f, req, arg);
    if (f->kind == FILE_LOOPCTL)
        return loop_ctl_ioctl(req, arg);
    if (f->kind == FILE_INODE && (req == FS_IOC_FIEMAP || req == FIBMAP))
        return file_fiemap(f->inode, req, arg);
    if (f->kind == FILE_INODE && req == 0xC0185879u)    /* FITRIM: struct fstrim_range { start, len, minlen } */
        return file_trim(f->inode, arg);
    if (f->kind == FILE_INODE && req == EXT4_IOC_RESIZE_FS)
        return file_resize(f->inode, arg);
    if (f->kind == FILE_SOCKET)
        current->net_use = f->sock->net;    /* (its namespace's interfaces) */
    if (f->kind == FILE_SOCKET && (req & 0xFF00) == 0x8900)
        return f->sock->v6 && (req == SIOCSIFADDR || req == SIOCDIFADDR || req == SIOCADDRT || req == SIOCDELRT) ? net_ioctl6(req, arg)
                                                                         : net_ioctl(req, arg);     /* the interface and route ioctls */
    if (f->kind == FILE_SOCKET)
        return sock_ioctl(f->sock, req, arg);
    if (f->kind != FILE_CONSOLE && f->kind != FILE_PTM)
        return -ENOTTY;
    if (req == 0x5441 && f->kind == FILE_PTM) {
        /* TIOCGPTPEER: the slave, opened by the master (arg: its open
           flags; as Linux, others ignored), without a lookup of /dev/pts/N */
        char name[16];
        ksnprintf(name, sizeof name, "%d", f->tty->index);
        struct inode *node;
        int err = fs_lookup(fs_ipath(mount_ptsroot()), name, &node);
        if (err < 0)
            return -EIO;
        struct file *s = file_open_dev(node, (int)(arg & (O_ACCMODE | 0400 /* O_NOCTTY */ | O_NONBLOCK | O_APPEND)), &err);
        if (!s)
            return err;
        mount_hold(s->mnt = mount_find(mount_ptsroot()));   /* (on devpts, for fstatfs) */
        int fd = fd_install(s, 0, (arg & O_CLOEXEC) != 0);
        if (fd < 0)
            file_close(s);
        return fd;
    }
    if (req == 0x54E1 && f->kind == FILE_PTM) {
        /* TTYHOST_NEW (Rainyday's): another tty-host master, made through
           one (whose opener had CAP_SYS_ADMIN): a confined driver makes one
           per device as they come (arg: O_NONBLOCK, O_CLOEXEC) */
        arg = oflags_in((uint32_t)arg);
        if (!f->tty->host)
            return -ENOTTY;
        struct tty *t = tty_host_new();
        if (!t)
            return -ENOSPC;
        struct file *n = file_new(FILE_PTM, O_RDWR | (int)(arg & O_NONBLOCK));
        if (!n) {
            pty_close_master(t);
            return -ENOMEM;
        }
        n->tty = t;
        n->inode = f->inode;
        file_hold_inode(n, f->inode);   /* (as an open of /dev/tty-host: its node held) */
        int fd = fd_install(n, 0, (arg & O_CLOEXEC) != 0);
        if (fd < 0)
            file_close(n);
        return fd;
    }
    if (req == TIOCSCTTY && (f->flags & O_ACCMODE) == O_WRONLY && !capable(CAP_SYS_ADMIN))
        return -EPERM;                  /* (as Linux: not through a write-only descriptor) */
    return tty_ioctl(f->tty, f->kind == FILE_PTM, req, arg);
}

/* ---- memory --------------------------------------------------------- */

/* [addr, addr+len) as the memory calls take it (ticket 0019): addr on a
   page, len rounded up to whole pages, all of it in the user half, with
   no sum that wraps. 0 and *end; -EINVAL: addr not on a page; -ENOMEM:
   past the user half. len 0 gives *end == addr (the caller decides). */
static long user_range(uint64_t addr, uint64_t len, uint64_t *end)
{
    if (addr & (PAGE_SIZE - 1))
        return -EINVAL;
    if (addr > USER_TOP || len > USER_TOP - addr)
        return -ENOMEM;
    *end = addr + PAGE_ROUND_UP(len);   /* (both page-aligned: still <= USER_TOP) */
    return 0;
}

static long sys_brk(uint64_t addr)
{
    struct proc *p = current;
    struct vma *h = p->mm->heap;
    if (addr < h->start || addr > USER_TOP)
        return (long)p->mm->brk;        /* (past the user half: the end rounded to 0) */
    /* (up to the old break, not the heap region's end: mprotect or madvise on
       part of the heap leaves it several regions, h the first of them) */
    uint64_t end = PAGE_ROUND_UP(addr), old = PAGE_ROUND_UP(p->mm->brk);
    if (end > old) {
        /* the new part must not run into another region */
        if (uvm_overlap(p, old, end))
            return (long)p->mm->brk;
        if (h->end == old && h->prot == (PROT_READ | PROT_WRITE)) {
            if (uvm_grow(p, old, end) < 0)
                return (long)p->mm->brk;
            h->end = end;
            uvm_resized(p, h);          /* (empty or not: in the tree or out) */
        } else {
            struct vma *v = uvm_may_grow(p, end - old, 1) ? uvm_new(p, old, end, PROT_READ | PROT_WRITE) : 0;
            if (!v)
                return (long)p->mm->brk;
            uvm_merge(p, v);
        }
    } else if (end < old && (uvm_sealed(p, end, old) || uvm_remove(p, end, old) < 0)) {
        return (long)p->mm->brk;        /* (h itself stays, empty if need be) */
    }
    p->mm->brk = addr;
    return (long)addr;
}


/* Anonymous memory, or a file's pages from the page cache, filled in on
   first touch. MAP_SHARED: the pages are the file's (writes reach it) and
   fork shares them; MAP_PRIVATE: a write copies the page. */
static long map_huge(uint64_t addr, uint64_t len, int prot, int flags, struct inode *ip);

static long lock_range(struct proc *p, uint64_t start, uint64_t end, int lock, int populate);
static uint64_t locked_bytes(struct proc *p);

static long mmap_inner(uint64_t addr, uint64_t len, int prot, int flags, long fd, uint64_t off)
{
    struct inode *ip = 0;
    int zero_nowrite = 0;
#ifdef MAP_KNOWN
    if ((flags & 3) == 3 && ((unsigned)flags & ~(unsigned)MAP_KNOWN))
        return -EOPNOTSUPP;             /* MAP_SHARED_VALIDATE with a flag not known */
#endif
    if (!(flags & (MAP_SHARED | MAP_PRIVATE)))      /* neither: Linux's EINVAL (after a bad fd's EBADF) */
        return !(flags & MAP_ANONYMOUS) && !fd_get(fd) ? -EBADF : -EINVAL;
    int implied = !(prot & PROT_EXEC) && (prot & PROT_READ) &&
                  (proc_leader(current)->personality & READ_IMPLIES_EXEC);
    if (implied)
        prot |= PROT_EXEC;
    if (!(flags & MAP_ANONYMOUS)) {
        struct file *f = fd_get(fd);
        if (!f)
            return -EBADF;
        if (!len)
            return -EINVAL;             /* (before the file's mode: Linux's do_mmap) */
        if (f->kind == FILE_VFIO_DEV || f->kind == FILE_VFIO_PLAT || f->kind == FILE_FB) {
            /* a gated device's registers, or the framebuffer: shared, and
               writable only through a descriptor open for writing */
            if (!(flags & MAP_SHARED))
                return -EINVAL;
            int rw = (f->flags & O_ACCMODE) == O_RDWR;
            if ((f->flags & O_ACCMODE) == O_WRONLY || ((prot & PROT_WRITE) && !rw))
                return -EACCES;
            long va;
            if (f->kind == FILE_FB) {
                struct file *mf = 0, *devf = 0;
                uint64_t foff = 0, pa = 0;
                va = fb_mmap(len, prot, off, &mf, &foff, &pa, &devf);
                if (va >= 0 && mf) {    /* (a display driver's buffer in memory: its memfd's pages) */
                    va = map_region(addr, len, prot & ~PROT_EXEC, flags, mf->inode, foff);
                    if (va >= 0)
                        uvm_find(current, (uint64_t)va)->flags |= VMA_NOEXEC;
                    file_put(mf);
                } else if (va >= 0) {
                    va = uvm_map_device(current, len, prot, pa, 1, devf);   /* write-combining */
                }
                if (devf)
                    file_put(devf);
            } else {
                va = f->kind == FILE_VFIO_PLAT ? vfio_plat_mmap(f, len, prot, off) : vfio_dev_mmap(f, len, prot, off);
            }
            if (va >= 0 && !rw)
                uvm_find(current, (uint64_t)va)->flags |= VMA_NOWRITE;
            return va;
        }
        if (f->kind == FILE_DRI || f->kind == FILE_DMABUF) {
            /* a DRM buffer: the server says which of its own memory
               (dev/dri.c), or a dma-buf says (dev/dribuf.c) */
            if (!(flags & MAP_SHARED))
                return -EINVAL;
            struct file *mf = 0, *devf = 0;
            uint64_t foff = 0, pa;
            int wc = 0;
            long r = f->kind == FILE_DRI ? dri_mmap(f, len, prot, off, &mf, &foff, &pa, &wc, &devf)
                                         : dribuf_mmap(f, len, prot, off, &mf, &foff, &pa, &wc, &devf);
            if (r < 0)
                return r;
            if (!mf) {                  /* a gated device's memory: the region holds its file */
                long va = uvm_map_device(current, len, prot, pa, wc, devf);
                if (devf)
                    file_put(devf);
                return va;
            }
            struct inode *mip = mf->inode;
            long va = (mip->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) && (prot & PROT_WRITE) ? -EPERM
                    : map_region(addr, len, prot & ~PROT_EXEC, flags, mip, foff);
            if (va >= 0)                /* (buffers: data, never code; and never more writable
                                           than the file behind them: mprotect may not add it) */
                uvm_find(current, (uint64_t)va)->flags |= VMA_NOEXEC |
                    ((mf->flags & O_ACCMODE) != O_RDWR || (mip->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))
                     ? VMA_NOWRITE : 0);
            file_put(mf);
            return va;
        }
        if (f->kind == FILE_KVM_VCPU) {  /* its kvm_run page, and port I/O's after it: data, shared */
            struct inode *kip = kvm_vcpu_pages(f, off, len);
            if (!kip || !(flags & MAP_SHARED))
                return -EINVAL;
            long va = map_region(addr, len, prot & ~PROT_EXEC, flags, kip, off);
            if (va >= 0)
                uvm_find(current, (uint64_t)va)->flags |= VMA_NOEXEC;
            return va;
        }
        if (f->kind == FILE_SOCKET) {   /* a packet socket's ring (net/packet.c) */
            struct inode *rip = packet_ring_pages(f->sock, off, len);
            if (!rip)
                return f->sock->domain == AF_PACKET ? -EINVAL : -ENODEV;
            if (!(flags & MAP_SHARED))
                return -EINVAL;
            long va = map_region(addr, len, prot & ~PROT_EXEC, flags, rip, 0);
            if (va >= 0)
                uvm_find(current, (uint64_t)va)->flags |= VMA_NOEXEC;
            return va;
        }
        if (f->kind == FILE_ZERO) {
            flags |= MAP_ANONYMOUS;
            /* (shared and not open for writing: never writable, as a file's) */
            if ((flags & MAP_SHARED) && (f->flags & O_ACCMODE) != O_RDWR) {
                if (prot & PROT_WRITE)
                    return -EACCES;
                zero_nowrite = 1;
            }
        } else if (f->kind != FILE_INODE || (f->inode->mode & S_IFMT) != S_IFREG)
            return -ENODEV;
        else
            ip = f->inode;
        if (off & (PAGE_SIZE - 1))
            return -EINVAL;
        if (len > USER_TOP || off + PAGE_ROUND_UP(len) < off)
            return len > USER_TOP ? -EINVAL : -EOVERFLOW;   /* (a file range that wraps: Linux's EOVERFLOW) */
        if (ip && ((f->flags & O_ACCMODE) == O_WRONLY ||
                   ((flags & MAP_SHARED) && (prot & PROT_WRITE) && (f->flags & O_ACCMODE) != O_RDWR)))
            return -EACCES;
        if (ip && implied && (mount_flags(f->mnt) & MNT_NOEXEC))
            prot &= ~PROT_EXEC;         /* (READ_IMPLIES_EXEC does not reach a noexec mount: Linux) */
        if (ip && (prot & PROT_EXEC) && (mount_flags(f->mnt) & MNT_NOEXEC))
            return -EPERM;              /* code from a noexec mount */
        if (ip && (flags & MAP_SHARED) && (prot & PROT_WRITE) &&
            (ip->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)))
            return -EPERM;              /* a sealed memfd */
    }
    if (flags & MAP_HUGETLB)
        return map_huge(addr, len, prot, flags, ip);
    long va = map_region(addr, len, prot, flags, ip, off);
    if (va >= 0 && zero_nowrite)
        uvm_find(current, (uint64_t)va)->flags |= VMA_NOWRITE;
    if (va >= 0 && ip) {
        /* what mprotect may never add (a file's region is never merged,
           so the region at va is this one, whole) */
        struct file *f = fd_get(fd);
        int deny = 0;
        if ((flags & MAP_SHARED) && ((f->flags & O_ACCMODE) != O_RDWR ||
                                     (ip->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))))
            deny |= VMA_NOWRITE;
        if (mount_flags(f->mnt) & MNT_NOEXEC)
            deny |= VMA_NOEXEC;
        uvm_find(current, (uint64_t)va)->flags |= deny;
    }
    return va;
}

/* MAP_HUGETLB: private anonymous memory in 2 MiB pieces, each physically
   contiguous and aligned, all there at once and never moved: what a
   driver gives a device to DMA into, finding the addresses in
   /proc/self/pagemap (as DPDK does without an IOMMU). The pages are
   ordinary 4 KiB ones to the MMU. No hugetlbfs files. */
static long map_huge(uint64_t addr, uint64_t len, int prot, int flags, struct inode *ip)
{
    if (ip || (flags & MAP_SHARED) || len == 0 || len > USER_TOP)
        return -EINVAL;
    len = (len + HUGE_SIZE - 1) & ~(uint64_t)(HUGE_SIZE - 1);
    struct proc *p = current;
    uint64_t va;
    if (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) {
        if (addr & (HUGE_SIZE - 1))
            return -EINVAL;
        long r = map_region(addr, len, prot, flags & ~MAP_HUGETLB, 0, 0);
        if (r < 0)
            return r;
        va = (uint64_t)r;
    } else {
        uint64_t gap = uvm_unmapped(p, len + HUGE_SIZE, addr);
        if (!gap)
            return -ENOMEM;
        va = (gap + HUGE_SIZE - 1) & ~(uint64_t)(HUGE_SIZE - 1);
        long r = map_region(va, len, prot, (flags & ~MAP_HUGETLB) | MAP_FIXED_NOREPLACE, 0, 0);
        if (r < 0)
            return r;
    }
    for (uint64_t at = 0; at < len; at += HUGE_SIZE) {
        uint64_t pa = frames_alloc_contig(HUGE_SIZE / PAGE_SIZE, HUGE_SIZE);
        if (!pa && ext2_reclaim(~0ull, 0))      /* (the page cache in the way: gone, once more) */
            pa = frames_alloc_contig(HUGE_SIZE / PAGE_SIZE, HUGE_SIZE);
        if (!pa) {
            uvm_remove(p, va, va + len);
            return -ENOMEM;
        }
        for (uint64_t o = 0; o < HUGE_SIZE; o += PAGE_SIZE)
            if (uvm_install(p, va + at + o, pa + o, (prot & PROT_WRITE) != 0) < 0) {
                for (uint64_t q = o; q < HUGE_SIZE; q += PAGE_SIZE)
                    frame_free(pa + q);
                uvm_remove(p, va, va + len);
                return -ENOMEM;
            }
    }
    return (long)va;
}

/* the region: placed (or fixed), and the file it maps held */
long map_region(uint64_t addr, uint64_t len, int prot, int flags, struct inode *ip, uint64_t off)
{
    if (len == 0 || len > USER_TOP)
        return -EINVAL;
    if ((flags & MAP_GROWSDOWN) && (ip || (flags & MAP_SHARED)))
        return -EOPNOTSUPP;             /* (a growing stack of private anonymous memory only) */
    len = PAGE_ROUND_UP(len);
    struct proc *p = current;
    /* RLIMIT_AS and RLIMIT_DATA: what it adds (a fixed map over regions
       replaces them: only the rest counts, as Linux) */
    int data = !(flags & MAP_SHARED) && (prot & PROT_WRITE);
    int fixed = (flags & MAP_FIXED) && !(flags & MAP_FIXED_NOREPLACE) && addr < USER_TOP && len <= USER_TOP - addr;
    uint64_t over = fixed ? uvm_mapped(p, addr, addr + len, 0) : 0;
    if (!uvm_may_grow(p, len - over, 0) || (data && !uvm_may_grow(p, len - (fixed ? uvm_mapped(p, addr, addr + len, 1) : 0), 1)))
        return -ENOMEM;
    if ((flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) && (flags & MAP_SHARED) && ip && !same_colour(addr, off) && uvm_low_ok(addr))
        return -EINVAL;                 /* (the cache would hold its pages twice: mm.h; Linux: the same) */
    long placed;
#ifdef MAP_32BIT
    if ((flags & MAP_32BIT) && !(flags & (MAP_FIXED | MAP_FIXED_NOREPLACE))) {
        uint64_t va32 = uvm_unmapped_in(p, len, addr, 0x40000000UL, 0x80000000UL);
        placed = va32 ? (long)va32 : -ENOMEM;
    } else
#endif
    if (ip && !(flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)))
        placed = uvm_place_like(p, addr, len, off);
    else
        placed = uvm_place(p, addr, len, (flags & MAP_FIXED_NOREPLACE) ? 2 : (flags & MAP_FIXED) ? 1 : 0);
    if (placed < 0)
        return placed;
    uint64_t va = (uint64_t)placed;
    if ((flags & MAP_SHARED) && !ip) {
        /* shared anonymous memory: the pages of a RAM file of its own, so
           that what either side of a fork touches later is still shared */
        ip = fs_anon_file(0600, "dev/zero");
        if (!ip)
            return -ENOMEM;
        off = va & ((uint64_t)colour_mask * PAGE_SIZE);     /* (its pages of their addresses' colours) */
        if (fs_truncate(ip, off + len) < 0) {
            inode_hold(ip);
            inode_drop(ip);
            return -ENOMEM;
        }
    }
    struct vma *v = uvm_new(p, va, va + len, prot & 7);
    if (!v) {
        if (ip && ip->nlink == 0) {     /* (the one just made goes again) */
            inode_hold(ip);
            inode_drop(ip);
        }
        uvm_discard(p, va, va + len);   /* (what placing it took) */
        return -ENOMEM;
    }
    v->shared = (flags & MAP_SHARED) != 0;
    if (ip) {
        v->ip = ip;
        v->off = off;
        inode_hold(ip);
        if (uvm_populate(p, v) < 0) {
            uvm_remove(p, va, va + len);
            return -ENOMEM;
        }
    } else {
        if (flags & MAP_GROWSDOWN)
            v->flags |= VMA_GROWSDOWN;  /* (kept apart from its neighbours by the flag) */
        uvm_merge(p, v);                /* (v may be gone: joined to a neighbour) */
    }
    return (long)va;
}

static long sys_munmap(uint64_t addr, uint64_t len)
{
    uint64_t end;
    if (len == 0 || user_range(addr, len, &end) < 0)
        return -EINVAL;
    if (uvm_sealed(current, addr, end))
        return -EPERM;
    return uvm_remove(current, addr, end) < 0 ? -ENOMEM : 0;
}

/* every page of [addr, addr+len) in a region (msync, mincore: else ENOMEM) */
static int range_mapped(struct proc *p, uint64_t addr, uint64_t len)
{
    /* by regions, not page by page: a huge PROT_NONE region would
       otherwise be walked 2^35 pages long under the lock (audit, as
       MAP_FIXED_NOREPLACE's was) */
    for (uint64_t va = addr; va < addr + len;) {
        struct vma *v = uvm_find(p, va);
        if (!v)
            return 0;
        va = v->end;
    }
    return 1;
}

/* msync: the shared file mappings in the range go to the disk */
static long sys_msync(uint64_t addr, uint64_t len, int flags)
{
    if ((flags & ~7) || ((flags & 1) && (flags & 4)))
        return -EINVAL;
    uint64_t end;
    long r = user_range(addr, len, &end);
    if (r < 0)
        return r;
    len = end - addr;
    if (!range_mapped(current, addr, len))
        return -ENOMEM;
    if (flags & 2)                      /* MS_INVALIDATE of locked pages: EBUSY, as Linux */
        for (struct vma *v = current->mm->vmas; v; v = v->next)
            if ((v->flags & VMA_LOCKED) && v->start < addr + len && v->end > addr)
                return -EBUSY;
    uvm_writeback(current->mm, addr, addr + len);
    return 0;
}

/* a byte per page of [lo, hi): a file's page not mapped here but in the page
   cache is in memory too (another process read it). Only to who may write
   the file or owns it (what others read is no business of the rest: 1 for
   all, as Linux since 5.2) */
static void file_resident(struct proc *p, uint64_t lo, uint64_t hi, uint8_t *k)
{
    for (uint64_t va = lo; va < hi;) {
        struct vma *v = uvm_find(p, va);
        uint64_t end = v && v->end < hi ? v->end : hi;
        struct inode *ip = v ? v->ip : 0;
        int told = ip && (current->fsuid == ip->uid || capable(CAP_FOWNER) || may(ip, 2) == 0);
        for (struct inode *b; ip && (b = fs_backing(ip));)
            ip = b;
        for (; va < end; va += PAGE_SIZE) {
            uint64_t at = ip ? (v->off + (va - v->start)) / PAGE_SIZE : 0;
            k[(va - lo) / PAGE_SIZE] = ip && (!told || (at < ip->npages && ip->pages[at]));
        }
    }
}

/* mincore: a byte per page, 1 if it is in memory */
static long sys_mincore(uint64_t addr, uint64_t len, unsigned long vec)
{
    struct proc *p = current;
    uint64_t end;
    long r = user_range(addr, len, &end);
    if (r < 0)
        return r;
    len = end - addr;
    if (!range_mapped(p, addr, len))
        return -ENOMEM;
    /* a part at a time; page tables that are not there are stepped over
       whole (uvm_next), and the CPU is given up now and then: a range of
       terabytes mapped but untouched was billions of lookups under the
       big lock, everything else stopped meanwhile */
    uint8_t k[256];
    for (uint64_t i = 0; i < len / PAGE_SIZE; i += sizeof k) {
        uint64_t m = len / PAGE_SIZE - i < sizeof k ? len / PAGE_SIZE - i : sizeof k;
        uint64_t lo = addr + i * PAGE_SIZE, hi = lo + m * PAGE_SIZE;
        file_resident(p, lo, hi, k);
        for (uint64_t va = uvm_next(p, lo, hi); va < hi; va = uvm_next(p, va + PAGE_SIZE, hi))
            k[(va - lo) / PAGE_SIZE] = 1;
        if (copy_to_user(vec + i, k, m))
            return -EFAULT;
        if ((i / sizeof k) % 64 == 63 && syscall_break() == 2)
            return -EINTR;              /* (killed: its answer goes nowhere) */
    }
    return 0;
}

#define MREMAP_MAYMOVE   1
#define MREMAP_FIXED     2

/* is [lo, hi) free of regions? */
static int range_free(struct proc *p, uint64_t lo, uint64_t hi)
{
    return lo < hi && hi <= USER_TOP && !uvm_overlap(p, lo, hi);
}

static uint64_t to_hint(int flags, uint64_t new_addr)
{
    return (flags & MREMAP_FIXED) ? new_addr : 0;
}

/* mremap: shrink, grow in place, or move: the pages themselves move to the
   new place (their frames are relinked, not copied) */
static long sys_mprotect(uint64_t a0, uint64_t a1, uint64_t a2)
{
    uint64_t end;
    long e = user_range(a0, a1, &end);
    if (e < 0)
        return e;
    if (a1 == 0)
        return 0;
    if (uvm_sealed(current, a0, end))
        return -EPERM;
    int prot = (int)a2 & 7;
    if ((prot & PROT_READ) && (proc_leader(current)->personality & READ_IMPLIES_EXEC))
        prot |= PROT_EXEC;
    int r = uvm_protect(current, a0, end, prot);
    return r == -3 ? -EACCES : r < 0 ? -ENOMEM : 0;
}

static long sys_mremap(uint64_t old, uint64_t old_size, uint64_t new_size, int flags,
                       uint64_t new_addr)
{
    struct proc *p = current;
    if ((old & (PAGE_SIZE - 1)) || (flags & ~(MREMAP_MAYMOVE | MREMAP_FIXED)) ||
        ((flags & MREMAP_FIXED) && !(flags & MREMAP_MAYMOVE)) || new_size == 0 ||
        new_size > USER_TOP)
        return -EINVAL;
    uint64_t old_end;
    if (user_range(old, old_size, &old_end) < 0)
        return -EINVAL;                 /* (an old_size that wrapped got past the region check) */
    old_size = old_end - old;
    new_size = PAGE_ROUND_UP(new_size);
    if (uvm_sealed(p, old, old + old_size) ||
        ((flags & MREMAP_FIXED) && uvm_sealed(p, PAGE_ROUND_DOWN(new_addr), new_addr + new_size)))
        return -EPERM;                  /* (first, as Linux: a sealed page inside splits the
                                           region, and its range across regions would be EFAULT) */
    struct vma *v = uvm_find(p, old);
    if (!v || old_size == 0 || old + old_size > v->end || v == p->mm->heap)
        return -EFAULT;
    if ((v->flags & VMA_IO) && new_size > old_size)
        return -EFAULT;                 /* (device memory has the size it has; Linux: VM_DONTEXPAND) */
    if (!(flags & MREMAP_FIXED)) {
        if (new_size <= old_size) {
            if (new_size < old_size)
                uvm_remove(p, old + new_size, old + old_size);
            return (long)old;
        }
        if (v->end == old + old_size && range_free(p, v->end, old + new_size) &&
            uvm_grow(p, v->end, old + new_size) == 0) {
            v->end = old + new_size;    /* grow in place */
            uvm_resized(p, v);
            return (long)old;
        }
        if (!(flags & MREMAP_MAYMOVE))
            return -ENOMEM;
    }
    uint64_t to = new_addr;
    if (flags & MREMAP_FIXED) {
        if ((to & (PAGE_SIZE - 1)) || to >= USER_TOP || new_size > USER_TOP - to ||
            (to < old + old_size && to + new_size > old))
            return -EINVAL;
        if (v->shared && !same_colour(to, old))
            return -EINVAL;             /* (mm.h; a private one's pages are copied) */
    }
    if (new_size > old_size && !uvm_may_grow(p, new_size - old_size, !v->shared && (v->prot & PROT_WRITE)))
        return -ENOMEM;                 /* (RLIMIT_AS, RLIMIT_DATA: the old one goes, so the difference) */
    long placed = (flags & MREMAP_FIXED) ? uvm_place(p, to_hint(flags, new_addr), new_size, 1) :
                  uvm_place_like(p, to_hint(flags, new_addr), new_size, old);
    if (placed < 0)
        return placed;
    to = (uint64_t)placed;
    struct vma *n = uvm_new(p, to, to + new_size, v->prot);
    if (!n) {
        uvm_discard(p, to, to + new_size);
        return -ENOMEM;
    }
    n->shared = v->shared;
    n->flags = v->flags;
    n->ip = v->ip;
    n->file = v->file;
    n->off = v->off + (old - v->start);
    if (n->ip)
        inode_hold(n->ip);
    if (n->file)
        file_dup(n->file);
    uint64_t keep = old_size < new_size ? old_size : new_size;
    if (uvm_move_pages(p, old, to, keep) < 0)
        return -ENOMEM;
    uvm_remove(p, old, old + old_size); /* the region; its pages have moved */
    uvm_merge(p, n);                    /* (with neighbours like it, as Linux's copy_vma) */
    return (long)to;
}

/* ---- the rest --------------------------------------------------------- */

struct rlimit {
    uint64_t cur, max;
};

/* prlimit64: read and/or set a resource limit of pid (0: the caller).
   Anyone may lower a limit; raising the hard one is root's. Another
   process's limits: root, or a process with all the same user ids. */
static long sys_prlimit(int pid, int resource, unsigned long new, unsigned long old)
{
    struct rlimit want = { 0, 0 };
    if (new && copy_from_user(&want, new, sizeof want))
        return -EFAULT;                 /* (copied in first, as Linux: before the lookup) */
    if (resource < 0 || resource >= NRLIMIT)
        return -EINVAL;
    resource = (int)array_index_nospec(resource, NRLIMIT);     /* (0163) */
    struct proc *p = pid ? proc_find_user(pid) : current;
    if (!p)
        return -ESRCH;
    p = proc_leader(p);
    if (p != proc_leader(current) && !capable(CAP_SYS_RESOURCE) &&
        (p->uid != current->uid || p->euid != current->uid || p->suid != current->uid))
        return -EPERM;
    if (new) {
        if (want.cur > want.max)
            return -EINVAL;
        if (want.max > p->rlim[resource].max && !capable(CAP_SYS_RESOURCE))
            return -EPERM;
        if (resource == 7 && want.max > (uint64_t)sysctl_nr_open)
            return -EPERM;              /* fs.nr_open: the descriptor table's size, or less */
    }
    /* the old limit is copied out after the new is set, but a bad buffer
       is refused first: no limit changes with EFAULT */
    if (old && !user_ok(old, sizeof(struct rlimit)))
        return -EFAULT;
    struct rlimit was = { p->rlim[resource].cur, p->rlim[resource].max };
    if (new) {
        /* every thread of the process */
        for (int i = 0; i < proc_hi; i++)
            if (procs[i].state != P_UNUSED && proc_leader(&procs[i]) == p) {
                procs[i].rlim[resource].cur = want.cur;
                procs[i].rlim[resource].max = want.max;
            }
    }
    return old ? copy_to_user(old, &was, sizeof was) : 0;
}

static long sys_getrlimit(int resource, uint64_t out)
{
    return sys_prlimit(0, resource, 0, out);
}

/* getpriority/setpriority: which 0 a process, 1 a process group, 2 a
   user (who 0: the caller's). The call returns 20 - nice. */
static long sys_priority(int which, int who, int set, int value)
{
    if (which < 0 || which > 2)
        return -EINVAL;
    if (who == 0)
        who = which == 0 ? current->pid : which == 1 ? current->pgid : (int)current->uid;
    else if (which != 2 && !(who = pid_global(who)))
        return -ESRCH;                  /* (one the caller cannot see) */
    if (value < -20)
        value = -20;
    if (value > 19)
        value = 19;
    int found = 0, best = 40, err = 0;
    for (int i = 0; i < proc_hi; i++) {
        struct proc *q = &procs[i];
        if (q->state == P_UNUSED || q->state == P_ZOMBIE)
            continue;
        /* PRIO_PROCESS names one thread, as Linux (find_task_by_vpid): a
           thread's id was ESRCH (RTKit raises a thread's priority by it) */
        int match = which == 0 ? q->pid == who : which == 1 ? q->pgid == who
                                                             : (int)q->uid == who;
        if (!match)
            continue;
        found = 1;
        if (!set) {
            if (20 - q->nice < best || best == 40)
                best = 20 - q->nice;
            continue;
        }
        if (!capable(CAP_SYS_NICE) && current->euid != q->uid && current->euid != q->euid) {
            err = -EPERM;
            continue;
        }
        /* lowered: within RLIMIT_NICE (20 - nice at most), else only with
           CAP_SYS_NICE (Linux's can_nice) */
        if (value < q->nice && (uint64_t)(20 - value) > current->rlim[13].cur && !capable(CAP_SYS_NICE)) {
            err = -EACCES;
            continue;
        }
        q->nice = value;
    }
    if (!found)
        return -ESRCH;
    return set ? err : best;
}

/* ioprio_get/ioprio_set: kept per process, for ionice; the disk has one
   queue, so it orders nothing */
static long sys_ioprio(int which, int who, int set, int value)
{
    if (which != 1)                     /* IOPRIO_WHO_PROCESS */
        return set ? 0 : 0;
    struct proc *p = who ? proc_find_user(who) : current;
    if (!p)
        return -ESRCH;
    if (!set)
        return p->ioprio;
    if (!capable(CAP_SYS_NICE) && current->euid != p->uid)
        return -EPERM;
    /* the class (Linux's ioprio_check_cap): realtime only with CAP_SYS_NICE
       or CAP_SYS_ADMIN; none with no data; an unknown class EINVAL */
    int cls = (value >> 13) & 7;
    if (cls == 1 && !capable(CAP_SYS_NICE) && !capable(CAP_SYS_ADMIN))
        return -EPERM;
    if ((cls == 0 && (value & 0x1FFF)) || cls > 3)
        return -EINVAL;
    p->ioprio = value;
    return 0;
}

static void field(char *dst, const char *s)
{
    size_t n = strlen(s);
    memcpy(dst, s, n + 1);
}

/* sethostname, setdomainname: name, len (no terminator needed); the
   namespace looked at after the copy in, which may sleep */
static long set_name65(int domain, unsigned long name, uint64_t len)
{
    if (len > 64)
        return -EINVAL;
    char k[65];
    if (copy_from_user(k, name, len))
        return -EFAULT;
    k[len] = 0;
    char *dst = domain ? ns_of(current, NS_UTS)->uts.domain : ns_of(current, NS_UTS)->uts.host;
    memcpy(dst, k, len + 1);
    changed(&uts_changes);
    return 0;
}

static long sys_uname(unsigned long out)
{
    char u[6 * 65];
    memset(u, 0, 6 * 65);
    field(u + 0 * 65, "Linux");         /* what programs test for */
    field(u + 1 * 65, ns_of(current, NS_UTS)->uts.host);    /* (this UTS namespace's) */
    field(u + 2 * 65, "6.0.0-rainyday");
    field(u + 3 * 65, "#1 Rainyday");
    field(u + 4 * 65, ARCH_MACHINE);
    field(u + 5 * 65, ns_of(current, NS_UTS)->uts.domain);
    return copy_to_user(out, u, sizeof u);
}

/* ---- time ---------------------------------------------------------- */

uint64_t boot_epoch;                    /* main.c: the CMOS clock at boot */
uint64_t boot_epoch_ns;                 /* and the part of a second, once the time is set */

struct timespec_k {
    int64_t sec, nsec;
};

#define CLOCK_REALTIME           0
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_REALTIME_COARSE    5
#define CLOCK_MONOTONIC_COARSE   6

/* the clocks: since boot (MONOTONIC, BOOTTIME, RAW), since 1970 (REALTIME,
   TAI, the alarm variants), or the CPU time used (in ticks) */
static long now_host(int clock, struct timespec_k *ts)
{
    uint64_t ns;
    struct proc *who;
    int thread;
    int cpu = cpu_clock_of(clock, &who, &thread);
    if (cpu < 0 || (!cpu && (clock > 11 || clock == 10))) {
        ts->sec = ts->nsec = 0;
        return -EINVAL;
    }
    if (cpu) {
        ns = cpu_clock_ns(who, thread);
    } else if (clock == CLOCK_REALTIME_COARSE || clock == CLOCK_MONOTONIC_COARSE) {
        ns = ticks * (1000000000 / HZ);
    } else {
        ns = clock_ns();
    }
    if (clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE || clock == 8 || clock == 11)
        ns += boot_epoch_ns;            /* REALTIME_ALARM 8, TAI 11 */
    ts->sec = (int64_t)(ns / 1000000000);
    ts->nsec = (int64_t)(ns % 1000000000);
    if (clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE || clock == 8 || clock == 11)
        ts->sec += (int64_t)boot_epoch;
    return 0;
}

/* the clock as the caller sees it: its time namespace's offsets on MONOTONIC and BOOTTIME (0095) */
static long now(int clock, struct timespec_k *ts)
{
    long r = now_host(clock, ts);
    if (r == 0)
        timens_apply(clock, &ts->sec, &ts->nsec, 1);
    return r;
}

int clock_read_host(int clock, int64_t *sec, int64_t *nsec)
{
    struct timespec_k ts;
    long r = now_host(clock, &ts);
    *sec = ts.sec;
    *nsec = ts.nsec;
    return (int)r;
}

/* the realtime clock moves by ns (adjtimex): the boot time it counts from */
void realtime_shift(int64_t ns)
{
    int64_t e = (int64_t)boot_epoch * 1000000000 + (int64_t)boot_epoch_ns + ns;
    boot_epoch = (uint64_t)(e / 1000000000);
    boot_epoch_ns = (uint64_t)(e % 1000000000);
    vdso_update();
}

/* the boot time on the realtime clock (the vDSO's vvar page) */
void realtime_base(uint64_t *sec, uint64_t *ns)
{
    *sec = boot_epoch;
    *ns = boot_epoch_ns;
}

void realtime_now(int64_t *sec, int64_t *nsec)
{
    struct timespec_k ts;
    now(CLOCK_REALTIME, &ts);
    *sec = ts.sec;
    *nsec = ts.nsec;
}

static uint64_t ticks_for(int64_t sec, int64_t nsec);

int clock_read(int clock, int64_t *sec, int64_t *nsec)
{
    struct timespec_k ts;
    long r = now(clock, &ts);
    *sec = ts.sec;
    *nsec = ts.nsec;
    return (int)r;
}

uint64_t ticks_after(int64_t sec, int64_t nsec)
{
    return ticks + ticks_for(sec, nsec);
}

uint64_t realtime_deadline(int64_t sec, int64_t nsec)
{
    struct timespec_k now_ts;
    now(CLOCK_REALTIME, &now_ts);
    int64_t left = ns_until(sec, nsec, now_ts.sec, now_ts.nsec);
    if (left <= 0)
        return ticks;
    uint64_t per = 1000000000 / HZ;
    return ticks + ((uint64_t)left + per - 1) / per;
}

/* setting the time of day (root): the boot time moves */
static long set_realtime(int64_t sec, int64_t nsec)
{
    if (sec < 0 || nsec < 0 || nsec >= 1000000000)
        return -EINVAL;                 /* (before the capability: Linux's do_sys_settimeofday64) */
    if (!capable(CAP_SYS_TIME))
        return -EPERM;
    uint64_t up = clock_ns();
    int64_t s = sec - (int64_t)(up / 1000000000), n = nsec - (int64_t)(up % 1000000000);
    if (n < 0) {
        n += 1000000000;
        s--;
    }
    boot_epoch = (uint64_t)s;
    boot_epoch_ns = (uint64_t)n;
    vdso_update();
    return 0;
}

static long sys_clock_settime(int clock, unsigned long in)
{
    if (clock != 0)
        return -EINVAL;
    struct timespec_k ts;
    if (copy_from_user(&ts, in, sizeof ts))
        return -EFAULT;
    return set_realtime(ts.sec, ts.nsec);
}

static long sys_settimeofday(unsigned long tv)
{
    if (!tv)
        return 0;                       /* only a time zone: kept by libc */
    int64_t t[2];
    if (copy_from_user(t, tv, sizeof t))
        return -EFAULT;
    int64_t usec = t[1];
    if (usec < 0 || usec >= 1000000 || t[0] < 0)
        return -EINVAL;                 /* (a time before 1970 too: Linux's timespec64_valid_settod) */
    return set_realtime(t[0], usec * 1000);
}

static long sys_clock_gettime(int clock, unsigned long out)
{
    struct timespec_k ts;
    long r = now(clock, &ts);
    return r ? r : put_user(ts, out);
}

static long sys_gettimeofday(unsigned long tv, unsigned long tz)
{
    if (tv) {
        struct timespec_k ts;
        now(0, &ts);
        int64_t t[2] = { ts.sec, ts.nsec / 1000 };
        if (copy_to_user(tv, t, sizeof t))
            return -EFAULT;
    }
    if (tz) {
        uint64_t zero = 0;
        if (put_user(zero, tz))
            return -EFAULT;
    }
    return 0;
}

static long sys_time(unsigned long out)
{
    struct timespec_k ts;
    now(0, &ts);
    uint8_t w[UWORD];
    put_word(w, (uint64_t)ts.sec);
    if (out && copy_to_user(out, w, sizeof w))
        return -EFAULT;
    return (long)ts.sec;
}

/* a period in ticks, rounded up */
static uint64_t ticks_period(int64_t sec, int64_t nsec)
{
    uint64_t t = (uint64_t)sec * HZ + ((uint64_t)nsec + 1000000000 / HZ - 1) / (1000000000 / HZ);
    return t ? t : 1;
}

/* a timeout from now in ticks: one more, as now is part way through a tick
   and the clock reads finer than the tick, so the wait is never short */
static uint64_t ticks_for(int64_t sec, int64_t nsec)
{
    uint64_t t = ticks_period(sec, nsec) + 1;
    if (current && sec >= 0 && nsec >= 0 && sec < (int64_t)(1ULL << 32)) {
        /* its exact end too: a sleep until that tick ends there (0087) */
        current->hr_tick = ticks + t;
        current->hr_ns = clock_ns() + (uint64_t)sec * 1000000000ULL + (uint64_t)nsec;
    }
    return t;
}

static int sleeper;                     /* a channel nothing wakes: timed sleeps */

/* ITIMER_REAL, kept by the process (its first thread) */
static void tv_from_ticks(int64_t *tv, uint64_t t)
{
    tv[0] = (int64_t)(t / HZ);
    tv[1] = (int64_t)(t % HZ) * (1000000 / HZ);
}

static uint64_t ticks_from_tv(const int64_t *tv)
{
    if (tv[0] == 0 && tv[1] == 0)
        return 0;
    return ticks_for(tv[0], tv[1] * 1000);
}

static void tv_from_ns(int64_t *tv, uint64_t ns)
{
    tv[0] = (int64_t)(ns / 1000000000);
    tv[1] = (int64_t)(ns % 1000000000 + 999) / 1000;
    if (tv[1] == 1000000)
        tv[0]++, tv[1] = 0;
}

/* what is left of ITIMER_REAL, in ticks: not counting the tick a timer is
   set with to never fire early (ticks_for's), so a timer read back never
   shows more than was set (alarm(5), then alarm(0): 5, not 6) */
static uint64_t alarm_left(const struct proc *l)
{
    uint64_t left = l->alarm_tick > ticks ? l->alarm_tick - ticks : 0;
    return left > 1 ? left - 1 : left;
}

/* an itimerval of ITIMER_REAL, VIRTUAL or PROF, into v[4] */
static void itimer_get(int which, int64_t *v)
{
    struct proc *l = proc_leader(current);
    if (which) {                        /* ITIMER_VIRTUAL, ITIMER_PROF */
        uint64_t value, interval;
        itimer_cpu_get(l, which - 1, &value, &interval);
        tv_from_ns(v, interval);
        tv_from_ns(v + 2, value);
        return;
    }
    tv_from_ticks(v, l->alarm_interval);
    tv_from_ticks(v + 2, alarm_left(l));
}

static long sys_getitimer(int which, unsigned long cur)
{
    if (which < 0 || which > 2)
        return -EINVAL;
    int64_t v[4];
    itimer_get(which, v);
    return copy_to_user(cur, v, sizeof v);
}

static long sys_setitimer(int which, unsigned long new, uint64_t old)
{
    if (which < 0 || which > 2)
        return -EINVAL;
    int64_t want[4] = { 0, 0, 0, 0 };
    if (new && copy_from_user(want, new, sizeof want))
        return -EFAULT;
    if (want[0] < 0 || want[2] < 0 || want[1] < 0 || want[1] >= 1000000 || want[3] < 0 ||
        want[3] >= 1000000)
        return -EINVAL;
    if (old) {                          /* (out before the timer changes: EFAULT changes nothing) */
        int64_t v[4];
        itimer_get(which, v);
        if (copy_to_user(old, v, sizeof v))
            return -EFAULT;
    }
    struct proc *l = proc_leader(current);
    if (which) {
        itimer_cpu_set(l, which - 1, (uint64_t)want[2] * 1000000000 + (uint64_t)want[3] * 1000,
                       (uint64_t)want[0] * 1000000000 + (uint64_t)want[1] * 1000);
        return 0;
    }
    uint64_t value = ticks_from_tv(want + 2);
    l->alarm_interval = value && (want[0] || want[1]) ? ticks_period(want[0], want[1] * 1000) : 0;
    l->alarm_tick = value ? ticks + value : 0;
    proc_deadline(l);
    return 0;
}

/* POSIX timers: ptimer.c, on kernel copies of the user's structures */
static long sys_timer_create(int clock, unsigned long sev, unsigned long idp)
{
    uint8_t k[64];
    if (sev && copy_from_user(k, sev, sizeof k))
        return -EFAULT;
    /* the id's place is checked first: a timer made is not taken back */
    if (!user_ok(idp, 4))
        return -EFAULT;
    int id;
    long r = ptimer_create(clock, sev ? k : 0, &id);
    if (r == 0 && put_user(id, idp))
        r = -EFAULT;
    return r;
}

static long sys_timer_settime(int id, int flags, unsigned long its, unsigned long old)
{
    int64_t k[4], o[4];
    if (!its)
        return -EINVAL;                 /* (no new value: Linux's do_timer_settime) */
    if (copy_from_user(k, its, sizeof k))
        return -EFAULT;
    if (old && !user_ok(old, sizeof o))
        return -EFAULT;                 /* (before the timer changes) */
    long r = ptimer_settime(id, flags, k, old ? o : 0);
    if (r == 0 && old && copy_to_user(old, o, sizeof o))
        r = -EFAULT;
    return r;
}

static long sys_timer_gettime(int id, unsigned long its)
{
    int64_t k[4];
    long r = ptimer_gettime(id, k);
    return r ? r : copy_to_user(its, k, sizeof k);
}

/* inotify_add_watch: the path, followed unless IN_DONT_FOLLOW, readable */
static long sys_inotify_add_watch(int fd, unsigned long path, uint32_t mask)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    if (!fd_get(fd))
        return -EBADF;
    struct inode *ip;
    int r = (mask & 0x02000000) ? fs_lookup_nofollow(current->cwd, (const char *)path, &ip)
                                : fs_lookup(current->cwd, (const char *)path, &ip);
    if (r < 0)
        return r;
    if ((r = may(ip, 4)) < 0)
        return r;
    return inotify_add(fd, ip, mask);
}

/* System V IPC (ipc.c): the user memory checked here */
/* The SysV IPC calls work on kernel copies of the caller's buffers: copied
   in before the call, out after it. A user access may sleep, and meanwhile
   the object be removed and its slot reused (an IPC_SET would change
   another's object, a GETALL write past a smaller set's), or a message
   be taken by another receiver (ticket 0023). in: IPC_SET (1) and SETALL
   (17) read the buffer; the other commands with one write it. */
static long ipc_bounced(long (*call)(int, int, void *, uint64_t), int id, int cmd,
                        unsigned long buf, uint64_t len, uint64_t num)
{
    int c = cmd & ~0x100;
    uint64_t k[512 / 8];
    memset(k, 0, sizeof k);
    if ((c == 1 || c == 17) && copy_from_user(k, buf, len))
        return -EFAULT;
    long r = call(id, cmd, k, num);
    if (r >= 0 && c != 1 && c != 17 && copy_to_user(buf, k, len))
        return -EFAULT;
    return r;
}

static long shmctl_k(int id, int cmd, void *k, uint64_t num)
{
    (void)num;
    return sys_shmctl(id, cmd, k);
}

static long msgctl_k(int id, int cmd, void *k, uint64_t num)
{
    (void)num;
    return sys_msgctl(id, cmd, k);
}

static long semctl_k(int id, int cmd, void *k, uint64_t num)
{
    return sys_semctl(id, (int)num, cmd, (unsigned long)k);
}

static long sys_shmctl_u(int id, int cmd, unsigned long buf)
{
    int c = cmd & ~0x100;
    if (c == 0 || c == 11 || c == 12)   /* RMID, LOCK, UNLOCK: no buffer */
        return sys_shmctl(id, cmd, 0);
    /* (IPC_INFO's struct shminfo64 is 9 words, SHM_INFO's struct shm_info
       an int and 5 words: only those are written back, as Linux; the
       whole shmid_ds wrote past a caller's smaller struct: LTP's msgctl12
       was killed so) */
    uint64_t len = c == 3 ? 9 * UWORD : c == 14 ? 6 * UWORD : SHMID_SIZE;
    return ipc_bounced(shmctl_k, id, cmd, buf, len, 0);
}

/* words32: the timeout is two 32-bit words (ipc's from a 32-bit program) */
static long semtimedop_in(int id, unsigned long ops, uint64_t nops, unsigned long timeout, int words32)
{
    if (nops > 64)
        return nops > 0x7FFFFFFF ? -EINVAL : -E2BIG;
    /* copied in once: semtimedop works on kernel memory (a read of the
       user's may sleep, and the set be removed meanwhile; and read twice,
       another thread could change it between) */
    uint16_t k[64 * 3];
    int64_t t[2];
    int32_t w[2];
    if (copy_from_user(k, ops, nops * 6) ||
        (timeout && (words32 ? copy_from_user(w, timeout, sizeof w) : copy_from_user(t, timeout, sizeof t))))
        return -EFAULT;
    if (timeout && words32)
        t[0] = w[0], t[1] = w[1];
    return sys_semtimedop(id, (const struct sembuf_k *)k, (int)nops, timeout ? t : 0);
}

static long sys_semtimedop_u(int id, unsigned long ops, uint64_t nops, unsigned long timeout)
{
    return semtimedop_in(id, ops, nops, timeout, 0);
}

static long sys_semctl_u(int id, int num, int cmd, uint64_t arg)
{
    long need = semctl_argsize(id, cmd);    /* (at most 250 semaphores: 500 bytes) */
    if (!need)
        return sys_semctl(id, num, cmd, arg);   /* (SETVAL's value, or nothing) */
    return ipc_bounced(semctl_k, id, cmd, arg, (uint64_t)need, (uint64_t)num);
}

#define MSGMAX_K 8192                   /* (ipc.c's MSGMAX: no message is longer) */

static long sys_msgsnd_u(int id, unsigned long msgp, uint64_t size, int flag)
{
    if ((int64_t)size < 0)
        return -EINVAL;
    uint8_t w[UWORD];                   /* (its type first, as Linux: EFAULT before EINVAL) */
    if (copy_from_user(w, msgp, sizeof w))
        return -EFAULT;
    int64_t mtype = arg_long(get_word(w));
    if (size > MSGMAX_K)
        return -EINVAL;
    char *k = kmalloc(8 + size);        /* (copied in first: as the ctl calls) */
    if (!k)
        return -ENOMEM;
    memcpy(k, &mtype, 8);
    if (copy_from_user(k + 8, msgp + UWORD, size)) {
        kfree(k);
        return -EFAULT;
    }
    long r = sys_msgsnd(id, k, size, flag);
    kfree(k);
    return r;
}

static long sys_msgrcv_u(int id, unsigned long msgp, uint64_t size, int64_t type, int flag)
{
    if ((int64_t)size < 0)
        return -EINVAL;
    /* checked first: a message taken off the queue is not put back */
    if (!user_ok(msgp, UWORD + size))
        return -EFAULT;
    if (size > MSGMAX_K)
        size = MSGMAX_K;
    char *k = kmalloc(8 + size);        /* (taken off the queue first, copied out after) */
    if (!k)
        return -ENOMEM;
    long r = sys_msgrcv(id, k, size, type, flag);
    uint64_t mtype;
    memcpy(&mtype, k, 8);
    put_word(k + 8 - UWORD, mtype);     /* (the type a long, just before the text) */
    if (r >= 0 && copy_to_user(msgp, k + 8 - UWORD, UWORD + (uint64_t)r))
        r = -EFAULT;
    kfree(k);
    return r;
}

static long sys_msgctl_u(int id, int cmd, unsigned long buf)
{
    if ((cmd & ~0x100) == 0)            /* IPC_RMID */
        return sys_msgctl(id, cmd, 0);
    int c = cmd & ~0x100;               /* (IPC_INFO, MSG_INFO: struct msginfo, 8 ints, only) */
    return ipc_bounced(msgctl_k, id, cmd, buf, c == 3 || c == 12 ? 32 : MSQID_SIZE, 0);
}

#ifdef __NR_socketcall
/* socketcall(which, args): the socket calls through one number, their
   arguments words in memory (i386's libcs, older ones of powerpc) */
static long dispatch_args(struct trapframe *tf, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                          uint64_t a3, uint64_t a4, uint64_t a5);

static long sys_socketcall(struct trapframe *tf, unsigned which, uint64_t args)
{
    static const struct { uint16_t nr; uint8_t n; } calls[] = {
        [1] = { __NR_socket, 3 }, [2] = { __NR_bind, 3 }, [3] = { __NR_connect, 3 }, [4] = { __NR_listen, 2 },
        [5] = { __NR_accept4, 3 }, [6] = { __NR_getsockname, 3 }, [7] = { __NR_getpeername, 3 },
        [8] = { __NR_socketpair, 4 }, [9] = { __NR_sendto, 4 }, [10] = { __NR_recvfrom, 4 },
        [11] = { __NR_sendto, 6 }, [12] = { __NR_recvfrom, 6 }, [13] = { __NR_shutdown, 2 },
        [14] = { __NR_setsockopt, 5 }, [15] = { __NR_getsockopt, 5 }, [16] = { __NR_sendmsg, 3 },
        [17] = { __NR_recvmsg, 3 }, [18] = { __NR_accept4, 4 }, [20] = { __NR_sendmmsg, 4 },
    };                                  /* (19, recvmmsg with 32-bit time: ENOSYS, the libcs' own number for it serves) */
    uint8_t b[6 * UWORD];
    uint64_t a[6] = { 0 };
    if (which < 1 || which > 20)
        return -EINVAL;
    which = (unsigned)array_index_nospec(which, 21);
    if (!calls[which].n)
        return -ENOSYS;
    if (copy_from_user(b, args, calls[which].n * UWORD))
        return -EFAULT;
    for (int i = 0; i < calls[which].n; i++)
        a[i] = get_word(b + i * UWORD);
#ifdef ARCH_OWN_NUMBERS                 /* (mips's flags, types and options, in memory here) */
    uint32_t w[6];
    for (int i = 0; i < 6; i++)
        w[i] = (uint32_t)a[i];
    arch_args_in(calls[which].nr, w, 0);
    for (int i = 0; i < 6; i++)
        a[i] = w[i];
#endif
    long r = dispatch_args(tf, calls[which].nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (which == 3)
        current->no_restart = 1;        /* (connect: never made twice; signal.c) */
    return r;
}
#endif

#ifdef __NR_ipc
/* ipc(call, first, second, third, ptr, fifth): the System V calls through one
   number, as powerpc's and i386's libcs make them (the older half of the
   arches had it) */
static long sys_ipc(uint32_t call, uint64_t first, uint64_t second, uint64_t third, uint64_t ptr, uint64_t fifth)
{
    uint8_t b[2 * UWORD];               /* (words of the program's) */
    switch (call & 0xFFFF) {
    case 1:  return sys_semtimedop_u((int)first, ptr, second, 0);
    case 2:  return sys_semget((int32_t)first, (int)second, (int)third);
    case 3:                                             /* (semctl's fourth, by address) */
        if (!ptr)
            return -EINVAL;
        if (copy_from_user(b, ptr, UWORD))
            return -EFAULT;
        return sys_semctl_u((int)first, (int)second, (int)third, get_word(b));
#ifdef ARCH_S390_ABI                    /* (five arguments: the timeout is the third) */
    case 4:  return sys_semtimedop_u((int)first, ptr, second, third);
#else
    case 4:  return semtimedop_in((int)first, ptr, second, fifth, UWORD == 4);
#endif
    case 11: return sys_msgsnd_u((int)first, ptr, (uint64_t)arg_long(second), (int)third);
    case 12:
        if (call >> 16)
            return sys_msgrcv_u((int)first, ptr, (uint64_t)arg_long(second), arg_long(fifth), (int)third);
        if (copy_from_user(b, ptr, sizeof b))           /* (the buffer and the type) */
            return -EFAULT;
        return sys_msgrcv_u((int)first, get_word(b), (uint64_t)arg_long(second), arg_long(get_word(b + UWORD)), (int)third);
    case 13: return sys_msgget((int32_t)first, (int)second);
    case 14: return sys_msgctl_u((int)first, (int)second, ptr);
    case 21: {
        long at = sys_shmat((int)first, ptr, (int)second);
        if (at < 0 && at > -4096)
            return at;
        put_word(b, (uint64_t)at);
        return copy_to_user(third, b, UWORD);
    }
    case 22: return sys_shmdt(ptr);
    case 23: return sys_shmget((int32_t)first, second, (int)third);
    case 24: return sys_shmctl_u((int)first, (int)second, ptr);
    }
    return -ENOSYS;
}
#endif

static long sys_alarm(uint64_t sec)
{
    struct proc *l = proc_leader(current);
    uint64_t left = alarm_left(l);
    l->alarm_interval = 0;
    l->alarm_tick = sec ? ticks + sec * HZ + 1 : 0;   /* (+1: never early, as ticks_for) */
    proc_deadline(l);
    return (long)((left + HZ - 1) / HZ);
}

static long sleep_ticks(uint64_t deadline, unsigned long rem)
{
    while (!deadline_passed(deadline)) {
        if (sleep_until(&sleeper, deadline) < 0) {
            if (rem) {
                uint64_t left = deadline > ticks ? deadline - ticks : 0;     /* (it may have passed since) */
                int64_t t[2] = { (int64_t)(left / HZ), (int64_t)(left % HZ) * (1000000000 / HZ) };
                if (copy_to_user(rem, t, sizeof t))
                    return -EFAULT;     /* (as Linux) */
            }
            return -EINTR;
        }
    }
    return 0;
}

/* a signal for one thread */
static long sys_tkill(int tgid, int tid, int sig)
{
    if (sig < 0 || sig > NSIG)
        return -EINVAL;
    struct proc *t = proc_find_user(tid);
    if (!t || t->state == P_ZOMBIE || (tgid > 0 && pid_vnr(t->tgid) != tgid))
        return -ESRCH;
    if (!may_signal(t, sig))
        return -EPERM;
    if (signal_init_drops(t, sig))
        return 0;
    struct ksiginfo k;
    siginfo_user(&k, SI_TKILL);         /* (glibc's setuid in a threaded process waits on its threads
                                           answering a signal with SI_TKILL, and ignores any other) */
    return sig ? signal_send_info(t, sig, &k) : 0;
}

/* pidfd_send_signal: as kill, or with a siginfo as rt_sigqueueinfo; a
   process's pidfd signals the process, a thread's the thread */
static long sys_pidfd_send_signal(int fd, int sig, unsigned long uinfo, unsigned flags)
{
    if (flags & ~7u)
        return -EINVAL;
    if (sig < 0 || sig > NSIG)
        return -EINVAL;
    int32_t u[32];                      /* the siginfo, copied in before the lookup */
    if (uinfo && copy_from_user(u, uinfo, sizeof u))
        return -EFAULT;
    int thread = 0;
    long err = -ESRCH;
    struct file *pf = fd_get(fd);
    int ppid = pf && pf->kind == FILE_INODE ? procfs_dir_pid(pf->inode) : -1;
    struct proc *t = 0;
    if (ppid > 0) {                     /* (an open /proc/<pid> serves as one: Linux's pidfd_send_signal) */
        for (int i = 0; i < proc_hi && !t; i++)
            if (procs[i].state != P_UNUSED && procs[i].state != P_ZOMBIE && procs[i].tgid == ppid)
                t = &procs[i];
    } else
        t = pidfd_proc(fd, &thread, &err);
    if (!t)
        return err;
    if (flags & 1)                      /* PIDFD_SIGNAL_THREAD */
        thread = 1;
    else if (flags & 2)                 /* PIDFD_SIGNAL_THREAD_GROUP */
        thread = 0;
    struct ksiginfo k;
    if (uinfo) {
        if (u[0] != sig)
            return -EINVAL;
        if ((u[SI_CODE_AT] >= 0 || u[SI_CODE_AT] == SI_TKILL) && (t->tgid != current->tgid || (flags & 4)))
            return -EPERM;              /* (a sender's forged siginfo: to itself only; a group's
                                           others had it, as Linux refuses, the second audit) */
        memset(&k, 0, sizeof k);
        k.code = u[SI_CODE_AT];
        k.pid = u[SI_FIELDS / 4];
        k.uid = u[SI_FIELDS / 4 + 1];
        k.value = get_word(u + SI_FIELDS / 4 + 2);
    } else {
        siginfo_user(&k, thread ? SI_TKILL : SI_USER);  /* (as Linux: a thread's is tkill's) */
    }
    if (flags & 4)                      /* PIDFD_SIGNAL_PROCESS_GROUP: its siginfo, to each */
        return signal_kill_group(t->pgid, sig, &k); /* (each member checked, as kill(-pgid)) */
    if (!may_signal(t, sig))
        return -EPERM;
    if (!sig)
        return 0;
    return thread ? signal_send_info(t, sig, &k) : signal_send_process_info(proc_leader(t), sig, &k);
}

/* pidfd_getfd: a copy of another process's descriptor (one it may trace) */
static long sys_pidfd_getfd(int pidfd, int targetfd, unsigned flags)
{
    if (flags)
        return -EINVAL;
    long err;
    struct proc *t = pidfd_proc(pidfd, 0, &err);
    if (!t)
        return err;
    if (t->state == P_ZOMBIE)
        return -ESRCH;
    if (t->tgid != current->tgid && !ptrace_may_attach(t))
        return -EPERM;                  /* (as Linux: PTRACE_MODE_ATTACH_REALCREDS) */
    if (targetfd < 0 || !t->fdt || targetfd >= t->fdt->max || !t->fdt->files[targetfd])
        return -EBADF;
    struct file *f = file_dup(t->fdt->files[targetfd]);
    int fd = fd_install(f, 0, 1);
    if (fd < 0)
        file_close(f);
    return fd;
}

/* the unknown tail of a structure that may grow: 0, -E2BIG (not all
   zero), or -EFAULT */
static long tail_zero(unsigned long va, uint64_t n)
{
    uint8_t k[256];
    for (uint64_t i = 0; i < n; i += sizeof k) {
        uint64_t m = n - i < sizeof k ? n - i : sizeof k;
        if (copy_from_user(k, va + i, m))
            return -EFAULT;
        for (uint64_t j = 0; j < m; j++)
            if (k[j])
                return -E2BIG;
    }
    return 0;
}

/* clone3: clone's arguments in a structure, which may grow (unknown
   trailing fields must be zero) */
static long sys_clone3(unsigned long uargs, uint64_t size)
{
    if (size < 64 || size > 4096)
        return size > 4096 ? -E2BIG : -EINVAL;
    uint64_t a[11] = { 0 };
    if (copy_from_user(a, uargs, size < sizeof a ? size : sizeof a))
        return -EFAULT;
    if (size > sizeof a) {
        long r = tail_zero(uargs + sizeof a, size - sizeof a);
        if (r)
            return r;
    }
    uint64_t flags = a[0], pidfd = a[1], child_tid = a[2], parent_tid = a[3], exit_signal = a[4];
    uint64_t stack = a[5], stack_size = a[6], tls = a[7];
    uint64_t set_tid_size = size >= 80 ? a[9] : 0, cgroup = size >= 88 ? a[10] : 0;
    uint64_t into = flags & CLONE_INTO_CGROUP;
    flags &= ~CLONE_INTO_CGROUP;
    if ((flags & 0xFF) || (flags >> 32 & ~1ULL) || exit_signal > NSIG || set_tid_size)
        return -EINVAL;                 /* the signal is its own field; bit 32: CLONE_CLEAR_SIGHAND */
    if ((flags & CLONE_CLEAR_SIGHAND) && (flags & 0x00000800))
        return -EINVAL;                 /* (handlers shared: none to clear) */
    if ((stack == 0) != (stack_size == 0))
        return -EINVAL;
    if ((flags & 0x00010000) && exit_signal)
        return -EINVAL;                 /* threads signal nobody */
    if (into) {                         /* the child starts in the cgroup the fd names */
        struct file *f = fd_get_raw((long)(int)cgroup);
        if (!f || (long)(int)cgroup != (long)cgroup)
            return -EBADF;
        if ((flags & 0x00010000) || !f->inode)
            return (flags & 0x00010000) ? -EINVAL : -EBADF;
        long r = cgroup_clone_into(f->inode);
        if (r < 0)
            return r;
    }
    long r = proc_fork(flags | exit_signal, stack ? stack + stack_size : 0, parent_tid, child_tid,
                       tls, pidfd);
    if (into)
        cgroup_clone_done();
    return r;
}

/* execveat: path from dirfd, or (AT_EMPTY_PATH, path "") the file dirfd */
static long sys_execveat(long dirfd, unsigned long path, uint64_t argv, uint64_t envp, int flags)
{
    if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW))
        return -EINVAL;
    if (!(path = user_path(path, 0)))
        return upath_err();
    const char *p = (const char *)path;
    char name[64];
    if (!*p) {
        if (!(flags & AT_EMPTY_PATH))
            return -ENOENT;
        struct file *f = fd_get_raw(dirfd);
        if (!f)
            return -EBADF;
        if (f->kind != FILE_INODE || !f->inode)
            return -EACCES;
        ksnprintf(name, sizeof name, "/dev/fd/%d", (int)dirfd);
        struct path at = { f->mnt, f->inode };      /* (the mount it was opened on: its noexec, nosuid, ro) */
        return proc_execveat(at, f->inode, name, (char *const *)(unsigned long)argv, (char *const *)(unsigned long)envp);
    }
    struct path dir;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    if (flags & AT_SYMLINK_NOFOLLOW) {
        struct inode *ip;
        if ((r = fs_lookup_nofollow(dir, p, &ip)) < 0)
            return r;
        if ((ip->mode & S_IFMT) == S_IFLNK)
            return -ELOOP;
    }
    return proc_execveat(dir, 0, p, (char *const *)(unsigned long)argv, (char *const *)(unsigned long)envp);
}

/* rt_sigqueueinfo, rt_tgsigqueueinfo: a signal with the sender's siginfo;
   one that pretends to come from the kernel only to oneself */
static long sys_sigqueueinfo(int tgid, int tid, int sig, unsigned long uinfo)
{
    if (sig < 1 || sig > NSIG)
        return -EINVAL;
    int32_t u[32];                      /* the siginfo, copied in before the lookup */
    if (copy_from_user(u, uinfo, sizeof u))
        return -EFAULT;
    struct proc *t = proc_find_user(tid > 0 ? tid : tgid);
    if (!t || t->state == P_ZOMBIE || (tid > 0 && pid_vnr(t->tgid) != tgid))
        return -ESRCH;
    if ((u[SI_CODE_AT] >= 0 || u[SI_CODE_AT] == SI_TKILL) && t->tgid != current->tgid)
        return -EPERM;
    if (!may_signal(t, sig))
        return -EPERM;
    if (signal_init_drops(t, sig))
        return 0;
    struct ksiginfo k;
    memset(&k, 0, sizeof k);
    k.code = u[SI_CODE_AT];
    const int32_t *v = u + SI_FIELDS / 4;
    k.pid = v[0] > 0 && pid_global(v[0]) ? pid_global(v[0]) : v[0];  /* (shown again as given) */
    k.uid = v[1];
    k.value = get_word(v + 2);
    return tid > 0 ? signal_send_info(t, sig, &k) : signal_send_process_info(proc_leader(t), sig, &k);
}


/* syslog(2), for dmesg: the kernel log (kprintf.c). Reading it takes
   CAP_SYSLOG (Linux's kernel.dmesg_restrict=1, as Ubuntu and others set
   it): the log holds kernel addresses (a fault's rip and rsp), which
   would show an attacker where the kernel is (ticket 0030) */
size_t klog_copy(char *dst, size_t n, int all);
size_t klog_unread(void);
void klog_clear(void);

/* wait for something new in the log (/proc/kmsg, syslog 2); -EINTR */
long klog_wait(void)
{
    while (!klog_unread())
        if (sleep_ticks(ticks + HZ / 10, 0) < 0)
            return -EINTR;
    return 0;
}

static long sys_syslog(int type, unsigned long buf, int len)
{
    if (type >= 2 && type != 10 && !capable(CAP_SYSLOG))
        return -EPERM;
    switch (type) {
    case 0: case 1:                     /* close, open */
        return 0;
    case 2:                             /* read, waiting for something new */
    case 3: case 4:                     /* read all (and clear) */
        if (!buf || len < 0 || !user_ok(buf, (uint64_t)len))
            return -EINVAL;
        if (type == 4 && !capable(CAP_SYSLOG))
            return -EPERM;
        if (type == 2 && klog_wait() < 0)
            return -EINTR;
        size_t kn = len < 65536 ? (size_t)len : 65536;  /* (the log's size) */
        char *k = kmalloc(kn ? kn : 1);
        if (!k)
            return -ENOMEM;
        long n = (long)klog_copy(k, kn, type != 2);
        if (type == 4)
            klog_clear();
        if (copy_to_user(buf, k, (uint64_t)n))
            n = -EFAULT;
        kfree(k);
        return n;
    case 5:                             /* clear */
        if (!capable(CAP_SYSLOG))
            return -EPERM;
        klog_clear();
        return 0;
    case 6: case 7: case 8:             /* console logging off, on, level */
        if (type == 8 && (len < 1 || len > 8))
            return -EINVAL;             /* (a level 1 to 8, as Linux's) */
        return capable(CAP_SYSLOG) ? 0 : -EPERM;
    case 9:                             /* bytes unread */
        return (long)klog_unread();
    case 10:                            /* the log's size */
        return 65536;
    }
    return -EINVAL;
}

static long sys_nanosleep(unsigned long req, uint64_t rem)
{
    int64_t ts[2];
    if (copy_from_user(ts, req, sizeof ts))
        return -EFAULT;
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
        return -EINVAL;
    return sleep_ticks(ticks + ticks_for(ts[0], ts[1]), rem);
}

static long sys_clock_nanosleep(int clock, int flags, unsigned long req, uint64_t rem)
{
    if (clock == 3 || (clock < 0 && (clock & 4)))
        return -EOPNOTSUPP;             /* (a thread's CPU clock: Linux sleeps on none) */
    int64_t ts[2];
    if (copy_from_user(ts, req, sizeof ts))
        return -EFAULT;
    if (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000)
        return -EINVAL;                 /* (a negative second too: Linux's timespec64_valid) */
    if (flags & 1) {                    /* TIMER_ABSTIME */
        struct timespec_k t;
        now(clock, &t);
        int64_t ds = ts[0] - t.sec, dn = ts[1] - t.nsec;
        if (dn < 0) {
            dn += 1000000000;
            ds--;
        }
        if (ds < 0)
            return 0;
        return sleep_ticks(ticks + ticks_for(ds, dn), 0);
    }
    return sleep_ticks(ticks + ticks_for(ts[0], ts[1]), rem);
}

/* times: in ticks, which are USER_HZ (100) */
static long sys_times(unsigned long out)
{
    if (out) {
        struct proc *l = proc_leader(current);
        uint64_t t[4], u, s;
        proc_times(l, &u, &s);
        t[0] = u / (1000000000 / HZ);
        t[1] = s / (1000000000 / HZ);
        t[2] = l->cutime / (1000000000 / HZ);
        t[3] = l->cstime / (1000000000 / HZ);
        if (copy_to_user(out, t, sizeof t))
            return -EFAULT;
    }
    return (long)ticks;
}

static long sys_getrusage(int who, unsigned long ru)
{
    struct proc *l = proc_leader(current);
    uint64_t u, s;
    if (who == 0)                       /* RUSAGE_SELF */
        proc_times(l, &u, &s);
    else if (who == -1)                 /* RUSAGE_CHILDREN */
        u = l->cutime, s = l->cstime;
    else if (who == 1)                  /* RUSAGE_THREAD */
        thread_times(current, &u, &s);
    else
        return -EINVAL;
    uint8_t k[RUSAGE_SIZE];
    rusage_fill(k, u, s);
    return copy_to_user(ru, k, sizeof k);
}


/* the program's struct sysinfo: uptime, loads[3], six sizes in words,
   procs (16 bits), then (word-aligned) totalhigh, freehigh, mem_unit */
#define SYSINFO_SIZE (UWORD == 4 ? 64 : 112)

static long sys_sysinfo(unsigned long out)
{
    uint8_t b[SYSINFO_SIZE];
    memset(b, 0, SYSINFO_SIZE);
    int64_t up = (int64_t)(ticks / HZ), upns = (int64_t)(ticks % HZ * (1000000000 / HZ));
    timens_apply(7, &up, &upns, 1);     /* (the caller's time namespace's, as /proc/uptime's) */
    put_word(b, (uint64_t)up + (upns > 0));         /* uptime, a part of a second counted as one, as Linux */
    unsigned long a[3];
    psi_loadavg(&a[0], &a[1], &a[2]);
    for (int i = 0; i < 3; i++)
        put_word(b + (1 + i) * UWORD, a[i] << 5);   /* loads (16 bits of fraction, the average has 11) */
    put_word(b + 4 * UWORD, frames_total() * PAGE_SIZE);   /* totalram */
    put_word(b + 5 * UWORD, frames_free() * PAGE_SIZE);    /* freeram */
    put_word(b + 6 * UWORD, fs_shmem * PAGE_SIZE);         /* sharedram */
    uint64_t st, sf;
    swap_totals(&st, &sf);
    put_word(b + 8 * UWORD, st * 1024);             /* totalswap */
    put_word(b + 9 * UWORD, sf * 1024);             /* freeswap */
    int n = 0;
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED)
            n++;
    uint16_t procs16 = (uint16_t)n;
    memcpy(b + 10 * UWORD, &procs16, 2);            /* procs */
    uint32_t unit = 1;
    memcpy(b + 13 * UWORD, &unit, 4);               /* mem_unit (after totalhigh, freehigh) */
    return copy_to_user(out, b, sizeof b);
}

/* ---- processes ------------------------------------------------------ */

static long sys_execve(unsigned long path, uint64_t argv, uint64_t envp)
{
    return proc_execve((const char *)path, (char *const *)(unsigned long)argv, (char *const *)(unsigned long)envp);
}

static long sys_setpgid(long pid_, long pgid_)
{
    int pid = (int)pid_, pgid = (int)pgid_;     /* (pid_t: ints, a libc may not sign-extend them) */
    if (pgid < 0)
        return -EINVAL;                 /* (first, as Linux's) */
    struct proc *p = pid ? proc_find_user((int)pid) : current;
    if (!p || p->state == P_ZOMBIE)
        return -ESRCH;
    p = proc_leader(p);
    struct proc *me = proc_leader(current);
    if (p != me) {                      /* a child: in this session, before its exec (Linux's EPERM, EACCES) */
        if (!p->parent || proc_leader(p->parent) != me)
            return -ESRCH;
        if (p->sid != me->sid)
            return -EPERM;
        if (p->execed)
            return -EACCES;
    }
    if (p->sid == p->pid)
        return -EPERM;                  /* (a session's leader) */
    int g = pgid ? pid_global((int)pgid) : p->pid;
    if (!g)
        return -EPERM;                  /* (no such group to join here) */
    if (g != p->pid) {                  /* (a group not its own: one there is, in its session: Linux's EPERM) */
        int found = 0;
        for (int i = 0; i < proc_hi && !found; i++)
            found = procs[i].state != P_UNUSED && procs[i].state != P_ZOMBIE &&
                    procs[i].pgid == g && procs[i].sid == p->sid;
        if (!found)
            return -EPERM;
    }
    for (int i = 0; i < proc_hi; i++)   /* (all its threads) */
        if (procs[i].state != P_UNUSED && procs[i].tgid == p->tgid)
            procs[i].pgid = g;
    return 0;
}

static long sys_getpgid(long pid)
{
    struct proc *p = pid ? proc_find_user((int)pid) : current;
    return p ? pid_vnr(p->pgid) : -ESRCH;
}

static long sys_getsid(long pid)
{
    struct proc *p = pid ? proc_find_user((int)pid) : current;
    return p ? pid_vnr(p->sid) : -ESRCH;
}

static long sys_setsid(void)
{
    struct proc *p = current;
    if (p->pgid == p->pid)
        return -EPERM;
    p->sid = p->pgid = p->pid;
    p->ctty = 0;
    return pid_vnr(p->sid);
}

static long sys_pause(void)
{
    while (sleep_on(&sleeper) == 0)
        ;
    return -EINTR;
}

static long sys_rt_sigsuspend(unsigned long set, uint64_t size)
{
    struct proc *p = current;
    uint64_t m;
    long e = sigset_in(&m, set, size);
    if (e)
        return e;
    p->saved_mask = p->sig_blocked;
    p->has_saved_mask = 1;
    p->sig_blocked = m & ~(SIGBIT(SIGKILL) | SIGBIT(SIGSTOP));
    while (sleep_on(&sleeper) == 0)
        ;
    return -EINTR;
}

static int64_t timespec_ticks(const int64_t *ts);

/* take a pending signal of set, waiting for one up to the timeout */
static long sys_rt_sigtimedwait(unsigned long set, unsigned long info, uint64_t tsp, uint64_t size)
{
    struct proc *p = current;
    uint64_t want;
    int64_t ts[2];
    long e = sigset_in(&want, set, size);
    if (e)
        return e;
    if ((tsp && copy_from_user(ts, tsp, sizeof ts)))
        return -EFAULT;
    /* info is checked first too: a signal taken is not put back */
    if (info && !user_ok(info, 128))
        return -EFAULT;
    want &= ~(SIGBIT(SIGKILL) | SIGBIT(SIGSTOP));
    int64_t t = timespec_ticks(tsp ? ts : 0);
    uint64_t deadline = t < 0 ? 0 : ticks + (uint64_t)t;
    for (;;) {
        struct ksiginfo k;
        int sig = signal_take(p, want, &k);
        if (sig) {
            if (info) {
                uint8_t si[128];
                siginfo_out(sig, &k, si);
                if (copy_to_user(info, si, sizeof si))
                    return -EFAULT;
            }
            return sig;
        }
        if (t == 0 || (t > 0 && deadline_passed(deadline)))
            return -EAGAIN;
        p->sig_waiting = want;
        int r = sleep_until(&sleeper, t > 0 ? deadline : 0);
        p->sig_waiting = 0;
        if (r < 0 && !(p->sig_pending & want))
            return -EINTR;              /* another signal, to be handled */
    }
}

static long sys_rt_sigpending(unsigned long set, uint64_t size)
{
    uint64_t m;
    if (sigset_in(&m, set, size) == -EINVAL)
        return -EINVAL;
    return sigset_out(current->sig_pending & current->sig_blocked, set);
}

static long sys_pipe2(unsigned long fds, int flags)
{
    if (!user_ok(fds, 8))               /* (checked first: nothing made, nothing to undo) */
        return -EFAULT;
    struct file *rd, *wr;
    int r = pipe_create(&rd, &wr);
    if (r < 0)
        return r;
    rd->flags |= flags & O_NONBLOCK;
    wr->flags |= flags & O_NONBLOCK;
    int a = fd_install(rd, 0, flags & O_CLOEXEC);
    if (a < 0) {
        file_close(rd);
        file_close(wr);
        return a;
    }
    int b = fd_install(wr, 0, flags & O_CLOEXEC);
    if (b < 0) {
        sys_close(a);
        file_close(wr);
        return b;
    }
    int32_t k[2] = { a, b };
    if (copy_to_user(fds, k, sizeof k)) {
        sys_close(a);                   /* (unmapped meanwhile) */
        sys_close(b);
        return -EFAULT;
    }
    return 0;
}

static long sys_dup3(long oldfd, long newfd, int flags)
{
    if (oldfd == newfd || (flags & ~O_CLOEXEC))
        return -EINVAL;
    long r = sys_dup2(oldfd, newfd);
    if (r >= 0)
        current->fdt->cloexec[newfd] = (flags & O_CLOEXEC) != 0;
    return r;
}

/* ---- waiting for files: poll and select ------------------------------ */

int file_poll(struct file *f)
{
    if (f->kind == FILE_INODE && f->inode && (f->psi_trig || f->inode->psi_res || cgroup_pressure_file(f->inode, 0, 0, 0)))
        return psi_trig_poll(f);
    if (FILE_IS_EVENT(f->kind))
        return event_poll(f);
    switch (f->kind) {
    case FILE_CONSOLE: return tty_poll(f->tty);
    case FILE_PTM:     return pty_master_poll(f->tty);
    case FILE_PIPE:    return pipe_poll(f->pipe, f->pipe_write, f->fifo_waited);
    case FILE_SOCKET:  return sock_poll(f->sock);
    case FILE_EVDEV:   return evdev_poll(f);
    case FILE_MOUSEDEV: return mousedev_poll(f);
    case FILE_UINPUT:  return uinput_poll(f);
    case FILE_FUSE:    return fuse_dev_poll(f);
    case FILE_SECCOMP: return seccomp_listener_poll(f);
    case FILE_DRI:     return dri_poll(f);
    case FILE_DRIHOST: return drihost_poll(f);
    case FILE_USBFS:   return usbfs_poll(f);
    case FILE_USBHOST: return usbhost_poll(f);
    case FILE_RULSW:   return rulsw_poll(f);
    case FILE_FENCE:
    case FILE_DMABUF:  return dribuf_poll(f);
    case FILE_TUN:     return tun_poll(f);
    case FILE_KMSG: {
        uint64_t pos = f->off, seq = f->seen;
        char one[1];
        long r = klog_record(&pos, &seq, one, 0);       /* (looked at: f's place kept) */
        return POLLOUT | (r == -32 ? POLLIN | POLLERR | POLLPRI : r != 0 ? POLLIN | 0x40 : 0);
    }
    }
    if (f->kind == FILE_INODE && f->inode && f->inode->changes) {
        int ev = POLLIN | POLLOUT | 0x40 | 0x100;       /* (POLLRDNORM, POLLWRNORM) */
        if (f->seen != *f->inode->changes) {
            f->seen = *f->inode->changes;               /* told once, as Linux */
            ev |= POLLERR | POLLPRI;
        }
        return ev;
    }
    return POLLIN | POLLOUT;
}

static int fd_poll(long fd)
{
    struct file *f = fd_peek(fd);
    if (f && (f->flags & O_PATH))
        f = 0;
    return f ? file_poll(f) : POLLNVAL;
}

struct pollfd_k {
    int32_t fd;
    int16_t events, revents;
};

static long do_poll(unsigned long ufds, uint64_t n, int64_t timeout_ticks)
{
    if (n > NFILE || (n > 4096 && n > current->rlim[7].cur))
        return -EINVAL;
    /* the array copied in once (8 bytes a descriptor), the revents copied out */
    struct pollfd_k *fds = kmalloc(n ? n * sizeof *fds : 1);
    if (!fds)
        return -ENOMEM;
    if (copy_from_user(fds, ufds, n * sizeof *fds)) {
        kfree(fds);
        return -EFAULT;
    }
    uint64_t deadline = timeout_ticks > 0 ? ticks + (uint64_t)timeout_ticks : 0;
    long count;
    for (;;) {
        count = 0;
        for (uint64_t i = 0; i < n; i++) {
            fds[i].revents = 0;
            if (fds[i].fd < 0)
                continue;
            int ev = fd_poll(fds[i].fd) & (fds[i].events | POLLERR | POLLHUP | POLLNVAL);
            fds[i].revents = (int16_t)ev;
            if (ev)
                count++;
        }
        if (count || timeout_ticks == 0 || deadline_passed(deadline))
            break;
        if (poll_sleep(deadline) < 0) {
            kfree(fds);
            return -EINTR;
        }
    }
    for (uint64_t i = 0; i < n; i++)
        if (put_user(fds[i].revents, ufds + i * sizeof *fds + 6)) {
            count = -EFAULT;
            break;
        }
    kfree(fds);
    return count;
}

static long sys_poll(uint64_t fds, uint64_t n, int timeout_ms)
{
    int64_t t = timeout_ms < 0 ? -1 : timeout_ms == 0 ? 0 : (int64_t)ticks_for(0, (int64_t)timeout_ms * 1000000);
    if (timeout_ms >= 1000)
        t = (int64_t)ticks_for(timeout_ms / 1000, (int64_t)(timeout_ms % 1000) * 1000000);
    return do_poll(fds, n, t);
}

static int64_t timespec_ticks(const int64_t *ts)    /* (a kernel copy, or 0) -1: forever */
{
    if (!ts)
        return -1;
    if (ts[0] == 0 && ts[1] == 0)
        return 0;
    return (int64_t)ticks_for(ts[0], ts[1]);
}

/* the signal mask for a wait (ppoll, pselect6, epoll_pwait): the old one
   comes back on the way out, after any signal it let in is delivered, as
   sigsuspend's does */
static int wait_mask(unsigned long set, uint64_t size)
{
    if (!set)
        return 0;
    uint64_t m;
    long e = sigset_in(&m, set, size);
    if (e)
        return (int)e;
    struct proc *p = current;
    p->saved_mask = p->sig_blocked;
    p->has_saved_mask = 1;
    p->sig_blocked = m & ~(SIGBIT(SIGKILL) | SIGBIT(SIGSTOP));
    return 0;
}

/* select, pselect6, ppoll: what is left of the timeout given at start,
   into its place (Linux's; one in memory only read stays as it is, and a
   program may ask that it does: STICKY_TIMEOUTS). unit: a nanosecond, or a
   microsecond's */
static void time_left(uint64_t at, const int64_t t[2], uint64_t start, int64_t unit)
{
    if (!at || (proc_leader(current)->personality & 0x4000000))
        return;
    uint64_t gone = clock_ns() - start;
    int64_t sec = t[0] + t[1] * unit / 1000000000 - (int64_t)(gone / 1000000000);
    int64_t ns = t[1] * unit % 1000000000 - (int64_t)(gone % 1000000000);
    if (ns < 0)
        ns += 1000000000, sec--;
    int64_t left[2] = { sec < 0 ? 0 : sec, sec < 0 ? 0 : ns / unit };
    (void)copy_to_user(at, left, sizeof left);
}

static long sys_ppoll(uint64_t fds, uint64_t n, uint64_t tsp, uint64_t set, uint64_t size)
{
    int64_t ts[2];
    if (tsp && copy_from_user(ts, tsp, sizeof ts))
        return -EFAULT;
    if (tsp && (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000))
        return -EINVAL;                 /* (as Linux's poll_select_set_timeout) */
    int r = wait_mask(set, size);
    if (r < 0)
        return r;
    uint64_t start = clock_ns();
    long got = do_poll(fds, n, timespec_ticks(tsp ? ts : 0));
    if (got != -EINVAL)
        time_left(tsp, ts, start, 1);
    return got;
}

/* ---- memfd_create: a RAM file in no directory ---- */

#define MFD_CLOEXEC       1
#define MFD_ALLOW_SEALING 2
#define MFD_NOEXEC_SEAL   8
#define MFD_EXEC          16

static long sys_memfd_create(unsigned long uname, unsigned flags)
{
    if (flags & ~(unsigned)(MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_NOEXEC_SEAL | MFD_EXEC))
        return -EINVAL;             /* MFD_HUGETLB: no huge pages */
    char full[260] = "memfd:";      /* (the name copied in once: ticket 0020) */
    if (uvm_strncpy(current, full + 6, uname, 250) < 0)
        return uvm_range_ok(current, uname, 250) ? -EINVAL : -EFAULT;   /* (longer than 249) */
    struct inode *ip = fs_anon_file((flags & MFD_NOEXEC_SEAL) ? 0666 : 0777, full);
    if (!ip)
        return -ENOMEM;
    ip->memfd = 1;                  /* seals only when asked for (as Linux) */
    ip->seals = (flags & MFD_ALLOW_SEALING) ? 0 : F_SEAL_SEAL;
    if (flags & MFD_NOEXEC_SEAL)
        ip->seals |= F_SEAL_EXEC;
    ip->uid = current->euid;
    ip->gid = current->egid;
    struct file *f = file_open_inode(ip, O_RDWR);
    if (!f) {
        inode_reclaim(ip);
        return -ENOMEM;
    }
    int fd = fd_install(f, 0, flags & MFD_CLOEXEC);
    if (fd < 0)
        file_close(f);
    return fd;
}

/* ---- the event files (fs/event.c) ---- */

#define EPOLL_EVENT_SIZE sizeof(struct epoll_event_k)     /* (12 or 16: fs.h) */

static long sys_epoll_pwait(int epfd, unsigned long events, int max, int64_t timeout, uint64_t set,
                            uint64_t size)
{
    if (max <= 0 || max > 65536)
        return -EINVAL;
    /* checked first: an event taken (one-shot, edge) is not given back */
    if (!user_ok(events, (uint64_t)max * EPOLL_EVENT_SIZE))
        return -EFAULT;
    int r = wait_mask(set, size);
    if (r < 0)
        return r;
    int kmax = max < 1024 ? max : 1024; /* (into the kernel: at most 1024 a call) */
    void *k = kmalloc((uint64_t)kmax * EPOLL_EVENT_SIZE);
    if (!k)
        return -ENOMEM;
    long got = epoll_wait_k(epfd, (struct epoll_event_k *)k, kmax, timeout);
    if (got > 0 && copy_to_user(events, k, (uint64_t)got * EPOLL_EVENT_SIZE))
        got = -EFAULT;
    kfree(k);
    return got;
}

static int64_t ms_ticks(int timeout_ms)
{
    if (timeout_ms < 0)
        return -1;
    if (timeout_ms == 0)
        return 0;
    return (int64_t)ticks_for(timeout_ms / 1000, (int64_t)(timeout_ms % 1000) * 1000000);
}

static long sys_epoll_ctl_u(int epfd, int op, int fd, unsigned long ev)
{
    uint8_t k[EPOLL_EVENT_SIZE];
    if (op != 2 && copy_from_user(k, ev, sizeof k))
        return -EFAULT;
    return sys_epoll_ctl(epfd, op, fd, op != 2 ? (const struct epoll_event_k *)k : 0);
}

static long sys_timerfd_settime_u(int fd, int flags, unsigned long its, unsigned long old)
{
    int64_t k[4], o[4];
    if (copy_from_user(k, its, sizeof k))
        return -EFAULT;
    if (old && !user_ok(old, sizeof o))
        return -EFAULT;                 /* (before the timer changes) */
    long r = sys_timerfd_settime(fd, flags, k, old ? o : 0);
    if (r == 0 && old && copy_to_user(old, o, sizeof o))
        r = -EFAULT;
    return r;
}

static long sys_timerfd_gettime_u(int fd, unsigned long its)
{
    int64_t k[4];
    long r = sys_timerfd_gettime(fd, k);
    return r ? r : copy_to_user(its, k, sizeof k);
}

static long sys_signalfd_u(int fd, unsigned long mask, uint64_t size, int flags)
{
    uint64_t m;
    long e = sigset_in(&m, mask, size);
    if (e)
        return e;
    return sys_signalfd4(fd, &m, flags);
}

/* select's sets: nfds bits each, in the program's longs (UWORD bytes: as
   many as nfds needs, as Linux reads them), copied in once and out once.
   Every word, not only the first: fd 64 up was once read as fd 0 up (the
   shift wrapped), and select(256, ...) with fd 3 set failed EBADF
   (TinyX's Xfbdev spun on it; ticket 0048). */
#define SEL_WORDS (1024 / 64 + 1)        /* on the stack; more than an fd_set has: a block */

static int sel_bit(const uint64_t *s, long fd) { return (s[fd / 64] >> (fd % 64)) & 1; }

/* set: five sets of words words each, zeroed */
static long select_in(uint64_t *set, long words, long nfds, unsigned long rset, unsigned long wset, unsigned long eset,
                      int64_t timeout_ticks)
{
    size_t bytes = (size_t)(nfds + UWORD * 8 - 1) / (UWORD * 8) * UWORD, all = (size_t)words * 8;
    uint64_t *want_r = set, *want_w = set + words, *want_e = set + 2 * words, *got_r = set + 3 * words,
             *got_w = set + 4 * words;
    if ((rset && copy_from_user(want_r, rset, bytes)) || (wset && copy_from_user(want_w, wset, bytes)) ||
        (eset && copy_from_user(want_e, eset, bytes)))
        return -EFAULT;                 /* (eset read only to fault as Linux does) */
    for (int i = 0; i < words; i++)
        want_r[i] = ubits(want_r[i]), want_w[i] = ubits(want_w[i]);
    for (long fd = nfds; fd < words * 64; fd++) {       /* (bits past nfds: not asked) */
        want_r[fd / 64] &= ~(1ULL << (fd % 64));
        want_w[fd / 64] &= ~(1ULL << (fd % 64));
    }
    for (int i = 0; i < words; i++)
        want_e[i] = ubits(want_e[i]);
    for (long fd = 0; fd < nfds; fd++)
        if ((sel_bit(want_r, fd) || sel_bit(want_w, fd) || sel_bit(want_e, fd)) && !fd_peek(fd))
            return -EBADF;              /* (a closed one in exceptfds too, as Linux) */
    uint64_t deadline = timeout_ticks > 0 ? ticks + (uint64_t)timeout_ticks : 0;
    for (;;) {
        memset(got_r, 0, 2 * all);
        long count = 0;
        for (long fd = 0; fd < nfds; fd++) {
            int r = sel_bit(want_r, fd), w = sel_bit(want_w, fd);
            if (!r && !w)
                continue;
            int ev = fd_poll(fd);
            if (r && (ev & (POLLIN | POLLHUP | POLLERR))) {
                got_r[fd / 64] |= 1ULL << (fd % 64);
                count++;
            }
            if (w && (ev & (POLLOUT | POLLERR))) {
                got_w[fd / 64] |= 1ULL << (fd % 64);
                count++;
            }
        }
        if (count || timeout_ticks == 0 || deadline_passed(deadline)) {
            for (int i = 0; i < words; i++)
                got_r[i] = ubits(got_r[i]), got_w[i] = ubits(got_w[i]);
            memset(want_e, 0, all);       /* (no exceptional conditions here) */
            if ((rset && copy_to_user(rset, got_r, bytes)) || (wset && copy_to_user(wset, got_w, bytes)) ||
                (eset && copy_to_user(eset, want_e, bytes)))
                return -EFAULT;
            return count;
        }
        if (poll_sleep(deadline) < 0)
            return -EINTR;
    }
}

static long do_select(long nfds, unsigned long rset, unsigned long wset, unsigned long eset, int64_t timeout_ticks)
{
    nfds = (int)nfds;                   /* (an int: a libc may not sign-extend it) */
    if (nfds < 0)
        return -EINVAL;
    long most = current->fdt->max > 1024 ? current->fdt->max : 1024;
    if (nfds > most)
        nfds = most;                    /* (Linux: no more than the table has) */
    long words = nfds / 64 + 1;
    if (words <= SEL_WORDS) {
        uint64_t set[5 * SEL_WORDS] = { 0 };
        return select_in(set, SEL_WORDS, nfds, rset, wset, eset, timeout_ticks);
    }
    uint64_t *set = kzalloc((uint64_t)words * 5 * 8);
    if (!set)
        return -ENOMEM;
    long r = select_in(set, words, nfds, rset, wset, eset, timeout_ticks);
    kfree(set);
    return r;
}

static long sys_select(long nfds, uint64_t r, uint64_t w, uint64_t e, unsigned long tvp)
{
    int64_t t = -1;
    int64_t tv[2];
    if (tvp) {
        if (copy_from_user(tv, tvp, sizeof tv))
            return -EFAULT;
        if (tv[0] < 0 || tv[1] < 0)
            return -EINVAL;             /* (as Linux's kern_select) */
        t = (tv[0] == 0 && tv[1] == 0) ? 0 : (int64_t)ticks_for(tv[0], tv[1] * 1000);
    }
    uint64_t start = clock_ns();
    long got = do_select(nfds, r, w, e, t);
    if (got != -EINVAL)
        time_left(tvp, tv, start, 1000);
    return got;
}

static long sys_pselect6(long nfds, uint64_t r, uint64_t w, uint64_t e, uint64_t tsp, unsigned long sig)
{
    int64_t ts[2];
    if (tsp && copy_from_user(ts, tsp, sizeof ts))
        return -EFAULT;
    if (tsp && (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000))
        return -EINVAL;                 /* (a negative time waited for ever: LTP's pselect02) */
    if (sig) {                          /* { const sigset_t *, size_t } */
        uint8_t k[2 * UWORD];
        if (copy_from_user(k, sig, sizeof k))
            return -EFAULT;
        int m = wait_mask(get_word(k), get_word(k + UWORD));
        if (m < 0)
            return m;
    }
    uint64_t start = clock_ns();
    long got = do_select(nfds, r, w, e, timespec_ticks(tsp ? ts : 0));
    if (got != -EINVAL)
        time_left(tsp, ts, start, 1);
    return got;
}

/* ---- more files ------------------------------------------------------ */

/* renameat2's flags: RENAME_NOREPLACE (the new name must be free) and
   RENAME_EXCHANGE (the two swap); RENAME_WHITEOUT (overlayfs's) and any
   other: EINVAL (they were dropped, a NOREPLACE replacing: 0055) */
#define RENAME_NOREPLACE 1
#define RENAME_EXCHANGE 2
static long sys_renameat2(long olddir, unsigned long oldp, long newdir, unsigned long newp, unsigned flags)
{
    if (flags & ~(unsigned)(RENAME_NOREPLACE | RENAME_EXCHANGE))
        return -EINVAL;
    if ((flags & RENAME_NOREPLACE) && (flags & RENAME_EXCHANGE))
        return -EINVAL;
    if (!(oldp = user_path(oldp, 0)) || !(newp = user_path(newp, 1)))
        return upath_err();
    struct path od, nd;
    int r = at_dir(olddir, oldp, &od);
    if (r < 0)
        return r;
    r = at_dir(newdir, newp, &nd);
    if (r < 0)
        return r;
    if ((r = landlock_move(od, (const char *)oldp, nd, (const char *)newp, 0, (flags & RENAME_EXCHANGE) != 0)) < 0)
        return r;
    if (flags & RENAME_EXCHANGE)
        return fs_exchange(od, (const char *)oldp, nd, (const char *)newp);
    if (flags & RENAME_NOREPLACE) {
        struct path t;
        if ((r = fs_lookup_path_nofollow(nd, (const char *)newp, &t)) == 0)
            return -EEXIST;
        if (r != -ENOENT)
            return r;
    }
    return fs_rename(od, (const char *)oldp, nd, (const char *)newp);
}

static long sys_renameat(long olddir, unsigned long oldp, long newdir, unsigned long newp)
{
    return sys_renameat2(olddir, oldp, newdir, newp, 0);
}

/* linkat: AT_SYMLINK_FOLLOW links what a symlink names (a /proc/self/fd/N
   too: systemd's link_fd), AT_EMPTY_PATH the file olddir is open on, with
   CAP_DAC_READ_SEARCH (Linux before 6.10; without it ENOENT, and callers
   take the /proc way, which needs the descriptor in hand) */
#define AT_SYMLINK_FOLLOW_  0x400
static long sys_linkat(long olddir, unsigned long oldp, long newdir, unsigned long newp, int flags)
{
    if (flags & ~(AT_SYMLINK_FOLLOW_ | AT_EMPTY_PATH))
        return -EINVAL;
    if (!(oldp = user_path(oldp, 0)) || !(newp = user_path(newp, 1)))
        return upath_err();
    struct path od, nd, old;
    int r = at_dir(newdir, newp, &nd);
    if (r < 0)
        return r;
    if (!*(const char *)oldp && (flags & AT_EMPTY_PATH)) {
        if (!capable(CAP_DAC_READ_SEARCH))
            return -ENOENT;
        struct file *f = (int)olddir == AT_FDCWD ? 0 : fd_get_raw(olddir);
        if ((int)olddir == AT_FDCWD)
            return -EPERM;              /* (the working directory: a directory) */
        if (!f)
            return -EBADF;
        if (!f->inode)
            return -ENOENT;             /* (a pipe, a socket) */
        old = (struct path){ f->mnt, f->inode };
        if (!old.mnt)
            old.mnt = mount_find(old.ip);
        if (current->landlock)
            return -EXDEV;              /* (Landlock: no directory to judge the source by) */
        return fs_link_path(old, nd, (const char *)newp);
    }
    if ((r = at_dir(olddir, oldp, &od)) < 0)
        return r;
    if ((r = landlock_move(od, (const char *)oldp, nd, (const char *)newp, 1, 0)) < 0)
        return r;
    if (!(flags & AT_SYMLINK_FOLLOW_))
        return fs_link(od, (const char *)oldp, nd, (const char *)newp);
    if ((r = fs_lookup_path(od, (const char *)oldp, &old)) < 0)
        return r;
    struct path self;
    if (current->landlock && (fs_lookup_path_nofollow(od, (const char *)oldp, &self) < 0 || self.ip != old.ip))
        return -EXDEV;                  /* (Landlock judged the symlink's directory, not the file's) */
    return fs_link_path(old, nd, (const char *)newp);
}

static long sys_symlinkat(unsigned long target, long dirfd, unsigned long path)
{
    if (!(target = user_path(target, 0)) || !(path = user_path(path, 1)))
        return upath_err();
    struct path dir;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    if ((r = landlock_parent(dir, (const char *)path, LL_MAKE_SYM)) < 0)
        return r;
    return fs_symlink(dir, (const char *)path, (const char *)target);
}

static long sys_readlinkat(long dirfd, unsigned long path, unsigned long buf, uint64_t n)
{
    if ((int)n <= 0)
        return -EINVAL;                 /* (an int bufsiz: Linux's do_readlinkat) */
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path dir;
    struct inode *ip;
    if (!*(const char *)path) {         /* "": the file dirfd is (an O_PATH symlink) */
        struct file *f = (int)dirfd == AT_FDCWD ? 0 : fd_get_raw(dirfd);
        if ((int)dirfd == AT_FDCWD)
            ip = current->cwd.ip;
        else if (!f)
            return -EBADF;
        else if (!(ip = f->kind == FILE_INODE ? f->inode : 0))
            return -EINVAL;
        if ((ip->mode & S_IFMT) != S_IFLNK)
            return -ENOENT;             /* ("" names no link: as Linux, not EINVAL) */
    } else {
        int r = at_dir(dirfd, path, &dir);
        if (r < 0)
            return r;
        r = fs_lookup_nofollow(dir, (const char *)path, &ip);
        if (r < 0)
            return r;
    }
    if ((ip->mode & S_IFMT) != S_IFLNK)
        return -EINVAL;
    /* the text in a kernel buffer (the inode's link is not read across a
       user write); a generated one (/proc/self/cwd) up to PATH_MAX */
    char *k;
    uint64_t size;
    if (ip->gen) {
        if (!(k = kmalloc(PATH_MAX)))
            return -ENOMEM;
        long g = ip->gen(ip, k, PATH_MAX);
        if (g < 0) {
            kfree(k);
            return g;
        }
        k[PATH_MAX - 1] = 0;
        size = strlen(k);
    } else {
        /* (the text, not ip->size: a hostile disk or FUSE server says a
           size the kept text does not have, and the copy ran past it into
           the heap: the second audit; the text is a C string) */
        size = 0;
        while (ip->link && size < ip->size && ip->link[size])
            size++;
        if (!(k = kmalloc(size ? size : 1)))
            return -ENOMEM;
        memcpy(k, ip->link, size);
    }
    uint64_t len = size < n ? size : n;
    long r = copy_to_user(buf, k, len) ? -EFAULT : (long)len;
    kfree(k);
    return r;
}

static long sys_mknodat(long dirfd, unsigned long path, uint32_t mode, uint64_t dev)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path dir;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    uint32_t type = mode & S_IFMT;
    if (type == 0)
        type = S_IFREG;
    if (type != S_IFREG && type != S_IFCHR && type != S_IFBLK && type != S_IFIFO &&
        type != S_IFSOCK)
        return -EINVAL;
    if ((type == S_IFCHR || type == S_IFBLK) && !capable(CAP_MKNOD))
        return -EPERM;                  /* device nodes are root's to make */
    /* the new encoding: major in bits 8..19, minor in 0..7 and 20..31 */
    uint32_t major = (uint32_t)((dev >> 8) & 0xFFF), minor = (uint32_t)((dev & 0xFF) | ((dev >> 12) & 0xFFF00));
    if ((r = landlock_parent(dir, (const char *)path, landlock_make_right(type))) < 0)
        return r;
    return fs_mknod(dir, (const char *)path, type | (mode & 07777) | S_UMASK,
                    DEV(major, minor));
}

static long sys_fchmodat(long dirfd, unsigned long path, uint32_t mode)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path dir, p;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    r = fs_lookup_path(dir, (const char *)path, &p);
    if (r < 0)
        return r;
    return do_chmod(p, mode);
}

static long sys_truncate(unsigned long path, int64_t size)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path p;
    int r = fs_lookup_path(current->cwd, (const char *)path, &p);
    if (r < 0)
        return r;
    struct inode *ip = p.ip;
    if ((ip->mode & S_IFMT) != S_IFREG)
        return -EISDIR;
    if (size < 0)
        return -EINVAL;
    if ((r = landlock_path(p, LL_TRUNCATE)) < 0)
        return r;
    if ((r = mount_writable(p)) < 0 || (r = may(ip, 2)) < 0)
        return r;
    if (ip->execs > 0)
        return -ETXTBSY;
    if ((uint64_t)size > ip->size && !fsize_ok((uint64_t)size))
        return -EFBIG;
    if ((r = lease_break(ip, 1, 0)) < 0)
        return r;
    file_kill_privs(ip, 0);
    if ((r = fs_truncate(ip, (uint64_t)size)) == 0)
        fsn_inode(ip, FSN_MODIFY);
    return r;
}

#define UTIME_NOW_  ((1L << 30) - 1)
#define UTIME_OMIT_ ((1L << 30) - 2)
/* t: atime, mtime (seconds and nanoseconds each); 0: now */
static long set_file_times(long dirfd, unsigned long path, const int64_t *t, int flags)
{
    const int64_t *times = t;
    if (times) {
        for (int k = 0; k < 4; k += 2)
            if (t[k + 1] != UTIME_OMIT_ && t[k + 1] != UTIME_NOW_ && (t[k + 1] < 0 || t[k + 1] > 999999999))
                return -EINVAL;
    }
    struct path p;
    if (path) {
        if (!(path = user_path(path, 0)))
            return upath_err();
    }
    if (path && !(*(const char *)path == 0 && (flags & AT_EMPTY_PATH))) {
        struct path dir;
        int r = at_dir(dirfd, path, &dir);
        if (r < 0)
            return r;
        r = (flags & AT_SYMLINK_NOFOLLOW) ? fs_lookup_path_nofollow(dir, (const char *)path, &p)
                                          : fs_lookup_path(dir, (const char *)path, &p);
        if (r < 0)
            return r;
    } else {
        /* the descriptor's file: "" with AT_EMPTY_PATH takes an O_PATH one
           too (a path lookup, as Linux), a NULL path (futimens) does not */
        if (path && (int)dirfd == AT_FDCWD) {
            p = current->cwd;           /* ("" from AT_FDCWD: the working directory) */
        } else {
            struct file *f = path ? fd_get_raw(dirfd) : fd_get(dirfd);
            if (!f || !f->inode)
                return -EBADF;
            p = (struct path){ f->mnt, f->inode };
        }
    }
    struct inode *ip = p.ip;
    if (times && t[1] == UTIME_OMIT_ && t[3] == UTIME_OMIT_)
        return 0;                       /* (nothing to set: not even the ctime, as Linux) */
    int wr = mount_writable(p);
    if (wr < 0)
        return wr;
    int explicit_times = times && (t[1] < ((1L << 30) - 2) || t[3] < ((1L << 30) - 2));
    if (!owner_or_root(ip) && (explicit_times || may(ip, 2) < 0))
        return explicit_times ? -EPERM : -EACCES;
    struct timespec_k ts;
    now(0, &ts);
    if (times) {
        /* atime (t[0], t[1]) and mtime (t[2], t[3]): UTIME_OMIT leaves one, UTIME_NOW is now */
        if (t[1] != UTIME_OMIT_) {
            ip->atime = t[1] == UTIME_NOW_ ? (uint64_t)ts.sec : (uint64_t)t[0];
            ip->atime_ns = (uint32_t)(t[1] == UTIME_NOW_ ? ts.nsec : t[1]);
        }
        if (t[3] != UTIME_OMIT_) {
            ip->mtime = t[3] == UTIME_NOW_ ? (uint64_t)ts.sec : (uint64_t)t[2];
            ip->mtime_ns = (uint32_t)(t[3] == UTIME_NOW_ ? ts.nsec : t[3]);
        }
    } else {
        ip->atime = ip->mtime = (uint64_t)ts.sec;
        ip->atime_ns = ip->mtime_ns = (uint32_t)ts.nsec;
    }
    fs_changed(ip);                     /* (the ctime: now, as Linux) */
    return 0;
}

#ifdef USER_ILP32                       /* the size a program gives with it: 88 where 64 bits are 8-aligned */
#ifdef ARCH_STATFS_FRSIZE_THIRD         /* (MIPS) */
#define STATFS64_SIZE 96
#define STATFS64_OK(n) ((n) == 96)
#else
#define STATFS64_SIZE 84
#define STATFS64_OK(n) ((n) == 84 || (n) == 88)
#endif
#elif defined ARCH_S390_ABI
#define STATFS64_OK(n) ((n) == 88)
#else
#define STATFS64_OK(n) ((n) == 120)
#endif

struct statfs_k {
    int64_t f_type, f_bsize;
    uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    int32_t f_fsid[2];
    int64_t f_namelen, f_frsize, f_flags, f_spare[4];
};

/* small: a 32-bit program's older struct, all words */
static long sys_statfs(struct path p, unsigned long out, int small)
{
    struct statfs_k k, *st = &k;
    if (ns_file(p.ip)) {
        memset(st, 0, sizeof *st);      /* a namespace file */
        st->f_type = NSFS_MAGIC;
        st->f_bsize = st->f_frsize = PAGE_SIZE;
        st->f_namelen = 255;
    } else if (!p.ip || !mount_statfs(p, st)) {
        memset(st, 0, sizeof *st);
        st->f_type = 0x858458f6;        /* RAMFS_MAGIC */
        st->f_flags = 0x20 | mount_flags(p.mnt);    /* (ST_VALID, and the mount's: a read-only clone) */
        st->f_bsize = st->f_frsize = PAGE_SIZE;
        st->f_blocks = frames_total();
        st->f_bfree = st->f_bavail = frames_free() + ext2_cached;
        st->f_namelen = 255;
    }
#ifdef USER_ILP32
#ifdef ARCH_STATFS_FRSIZE_THIRD
    struct {
        uint32_t type, bsize, frsize, pad;
        uint64_t n[5];
        int32_t fsid[2];
        uint32_t namelen, flags, spare[5], pad2;
    } own = { (uint32_t)st->f_type, (uint32_t)st->f_bsize, (uint32_t)st->f_frsize, 0,
              { st->f_blocks, st->f_bfree, st->f_files, st->f_ffree, st->f_bavail },
              { st->f_fsid[0], st->f_fsid[1] }, (uint32_t)st->f_namelen, (uint32_t)st->f_flags, { 0 }, 0 };
    _Static_assert(sizeof own == STATFS64_SIZE, "statfs64");
    if (!small)
        return copy_to_user(out, &own, sizeof own);
#endif
    if (small) {
        if ((st->f_blocks | st->f_bfree | st->f_bavail | st->f_files | st->f_ffree) >> 32)
            return -EOVERFLOW;
        uint32_t w[16] = { (uint32_t)st->f_type, (uint32_t)st->f_bsize, (uint32_t)st->f_blocks,
            (uint32_t)st->f_bfree, (uint32_t)st->f_bavail, (uint32_t)st->f_files, (uint32_t)st->f_ffree,
            (uint32_t)st->f_fsid[0], (uint32_t)st->f_fsid[1], (uint32_t)st->f_namelen,
            (uint32_t)st->f_frsize, (uint32_t)st->f_flags };
#ifdef ARCH_STATFS_FRSIZE_THIRD
        w[2] = own.frsize;
        for (int i = 0; i < 5; i++)
            w[3 + i] = (uint32_t)own.n[i];
        w[8] = (uint32_t)own.fsid[0], w[9] = (uint32_t)own.fsid[1], w[10] = own.namelen, w[11] = own.flags;
#endif
        return copy_to_user(out, w, sizeof w);
    }
    /* struct statfs64 of the 32-bit ABIs: 84 bytes of it */
    struct {
        uint32_t type, bsize;
        uint64_t n[5];
        int32_t fsid[2];
        uint32_t namelen, frsize, flags, spare[4], pad;
    } s = { (uint32_t)st->f_type, (uint32_t)st->f_bsize,
            { st->f_blocks, st->f_bfree, st->f_bavail, st->f_files, st->f_ffree },
            { st->f_fsid[0], st->f_fsid[1] }, (uint32_t)st->f_namelen, (uint32_t)st->f_frsize,
            (uint32_t)st->f_flags, { 0 }, 0 };
    return copy_to_user(out, &s, STATFS64_SIZE);
#elif defined ARCH_S390_ABI
    (void)small;
    struct {
        uint32_t type, bsize;
        uint64_t n[5];
        int32_t fsid[2];
        uint32_t namelen, frsize, flags, spare[5];
    } s = { (uint32_t)st->f_type, (uint32_t)st->f_bsize, { st->f_blocks, st->f_bfree, st->f_bavail, st->f_files, st->f_ffree },
            { st->f_fsid[0], st->f_fsid[1] }, (uint32_t)st->f_namelen, (uint32_t)st->f_frsize, (uint32_t)st->f_flags, { 0 } };
    _Static_assert(sizeof s == 88, "s390's struct statfs");
    return copy_to_user(out, &s, sizeof s);
#else
    (void)small;
    return copy_to_user(out, st, sizeof *st);
#endif
}

/* ---- scheduling policy (sched_*) ---- */

#define SCHED_OTHER 0
#define SCHED_FIFO  1
#define SCHED_RR    2
#define SCHED_BATCH 3
#define SCHED_IDLE  5
#define SCHED_RESET_ON_FORK 0x40000000

static int policy_ok(int policy)
{
    return policy == SCHED_OTHER || policy == SCHED_FIFO || policy == SCHED_RR ||
           policy == SCHED_BATCH || policy == SCHED_IDLE;
}

static int rt_policy(int policy)
{
    return policy == SCHED_FIFO || policy == SCHED_RR;
}

/* the thread a sched_* call names (0: the caller), if the caller may change it */
static struct proc *sched_target(int pid, int change, long *err)
{
    *err = 0;
    if (pid < 0) {
        *err = -EINVAL;
        return 0;
    }
    struct proc *q = pid ? proc_find_user(pid) : current;
    if (!q) {                           /* (one that exited and is not waited for is there, as Linux) */
        *err = -ESRCH;
        return 0;
    }
    if (change && !capable(CAP_SYS_NICE) && current->euid != q->uid && current->euid != q->euid) {
        *err = -EPERM;
        return 0;
    }
    return q;
}

/* policy < 0: keep the thread's own; prio: the sched_param's, copied in */
static long sched_set(int pid, int policy, int prio)
{
    long err;
    struct proc *q = sched_target(pid, 1, &err);
    if (!q)
        return err;
    int reset = 0;
    if (policy < 0) {
        policy = q->policy & 0xFF;
    } else {
        reset = policy & SCHED_RESET_ON_FORK;
        policy &= ~SCHED_RESET_ON_FORK;
    }
    if (!policy_ok(policy))
        return -EINVAL;
    if (rt_policy(policy) ? prio < 1 || prio > 99 : prio != 0)
        return -EINVAL;
    if (rt_policy(policy) && !capable(CAP_SYS_NICE) && prio > (int)current->rlim[14].cur)
        return -EPERM;                  /* RLIMIT_RTPRIO */
    q->policy = policy | reset;
    q->rt_prio = rt_policy(policy) ? prio : 0;
    return 0;
}

/* sched_setparam, sched_setscheduler: struct sched_param { int prio; } */
static long sys_sched_set(int pid, int policy, unsigned long param)
{
    int32_t prio;
    if (!param || pid < 0)
        return -EINVAL;                 /* (before the copy, as Linux's do_sched_setscheduler) */
    if (get_user(prio, param))
        return -EFAULT;
    return sched_set(pid, policy, prio);
}

static long sys_sched_getparam(int pid, unsigned long param)
{
    if (!param || pid < 0)
        return -EINVAL;
    long err;
    struct proc *q = sched_target(pid, 0, &err);
    if (!q)
        return err;
    int32_t prio = q->rt_prio;
    return put_user(prio, param);
}

static long sys_sched_getscheduler(int pid)
{
    long err;
    struct proc *q = sched_target(pid, 0, &err);
    return q ? q->policy : err;
}

static long sys_sched_rr_get_interval(int pid, unsigned long ts)
{
    long err;
    struct proc *q = sched_target(pid, 0, &err);
    if (!q)
        return err;
    int fifo = (q->policy & 0xFF) == SCHED_FIFO;
    int64_t t[2] = { 0, fifo ? 0 : (q->policy & 0xFF) == SCHED_RR ? 100000000 : 1000000000 / HZ };
    return copy_to_user(ts, t, sizeof t);
}

/* struct sched_attr: size, policy, flags, nice, priority (and deadline fields) */
static long sys_sched_setattr(int pid, unsigned long attr, unsigned flags)
{
    if (flags || !attr || pid < 0)
        return -EINVAL;
    uint8_t a[48];
    if (copy_from_user(a, attr, sizeof a))
        return -EFAULT;
    uint32_t size = *(const uint32_t *)a;
    if (size && size < 48)
        return -E2BIG;
    uint32_t policy = *(const uint32_t *)(a + 4);
    uint64_t aflags = *(const uint64_t *)(a + 8);
    int32_t nice = *(const int32_t *)(a + 16);
    int32_t prio = *(const int32_t *)(a + 20);
    if (aflags & ~(uint64_t)1)          /* SCHED_FLAG_RESET_ON_FORK only */
        return -EINVAL;
    long r = sched_set(pid, (int)policy | ((aflags & 1) ? SCHED_RESET_ON_FORK : 0), prio);
    if (r < 0)
        return r;
    if (!rt_policy((int)policy)) {
        if (nice < -20)
            nice = -20;
        if (nice > 19)
            nice = 19;
        struct proc *q = pid ? proc_find_user(pid) : current;
        if (nice < q->nice && !capable(CAP_SYS_NICE))
            return -EPERM;
        q->nice = nice;
    }
    return 0;
}

static long sys_sched_getattr(int pid, unsigned long attr, unsigned size, unsigned flags)
{
    if (flags || size < 48 || size > 4096 || !attr || pid < 0)
        return -EINVAL;
    long err;
    struct proc *q = sched_target(pid, 0, &err);
    if (!q)
        return err;
    uint8_t a[48];
    memset(a, 0, 48);
    *(uint32_t *)a = 48;
    *(uint32_t *)(a + 4) = (uint32_t)(q->policy & 0xFF);
    *(uint64_t *)(a + 8) = (q->policy & SCHED_RESET_ON_FORK) ? 1 : 0;
    *(int32_t *)(a + 16) = q->nice;
    *(uint32_t *)(a + 20) = (uint32_t)q->rt_prio;
    return copy_to_user(attr, a, sizeof a);
}

static long sys_sched_setaffinity(int pid, uint64_t size, unsigned long mask)
{
    uint64_t m = 0;                     /* (the first 64 CPUs: all there can be) */
    if (copy_from_user(&m, mask, size < 8 ? size : 8))
        return -EFAULT;
    long err;
    struct proc *q = sched_target(pid, 1, &err);
    if (!q)
        return err;
    uint64_t online = ncpu >= 64 ? ~0ULL : (1ULL << ncpu) - 1;
    m = ubits(m) & online;
    if (!m || !(m & cgroup_cpus(q)))
        return -EINVAL;                 /* none of the CPUs there are, or its cpuset has */
    q->cpus_user = m == online ? 0 : m;
    cgroup_cpus_apply(q);               /* (what it asked within its cpuset; one running elsewhere moves) */
    return 0;
}

/* ---- mlock and kin: a locked region's pages never go out to swap
   (VMA_LOCKED, mm/swap.c), and are brought in at once (MLOCK_ONFAULT,
   MCL_ONFAULT: as they are touched) ---- */

/* [start, end) marked locked (lock) or not; populate: its pages in now */
/* mmap; MAP_LOCKED: the region locked and its pages brought in, as
   mlock's (RLIMIT_MEMLOCK first: EAGAIN, Linux's mlock_future_ok) */
static long sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, long fd, uint64_t off)
{
#ifdef MAP_LOCKED
    if ((flags & MAP_LOCKED) && len && !capable(CAP_IPC_LOCK) &&
        locked_bytes(current) + PAGE_ROUND_UP(len) > current->rlim[8].cur)
        return -EAGAIN;
#endif
    long va = mmap_inner(addr, len, prot, flags, fd, off);
#ifdef MAP_LOCKED
    if (va >= 0 && (flags & MAP_LOCKED))
        lock_range(current, (uint64_t)va, (uint64_t)va + PAGE_ROUND_UP(len), 1, 1);  /* (a page not brought in: not an error, as Linux) */
#endif
    return va;
}

/* does a lock bring a region's pages in as writes? A private writable one's,
   as Linux: its own pages now, not the zero page or the file's, and no
   fault (and no memory needed) at the first write later */
static int lock_write(const struct vma *v)
{
    return !v->shared && (v->prot & PROT_WRITE);
}

static long lock_range(struct proc *p, uint64_t start, uint64_t end, int lock, int populate)
{
    if (start == end)
        return 0;
    if (!uvm_range_ok(p, start, end - start))
        return -ENOMEM;
    if (uvm_split(p, start, end) < 0)
        return -EAGAIN;
    for (struct vma *v = p->mm->vmas; v; v = v->next) {
        if (v->end <= start || v->start >= end)
            continue;
        v->flags = lock ? v->flags | VMA_LOCKED : v->flags & ~VMA_LOCKED;
        if (populate && lock && v->prot && !(v->flags & VMA_IO))
            for (uint64_t va = v->start; va < v->end; va += PAGE_SIZE)
                if (uvm_fault_wait(p, va, lock_write(v)) == -ENOMEM)
                    return -ENOMEM;
    }
    return 0;
}

static uint64_t locked_bytes(struct proc *p)
{
    uint64_t n = 0;
    for (struct vma *v = p->mm->vmas; v; v = v->next)
        if (v->flags & VMA_LOCKED)
            n += v->end - v->start;
    return n;
}

static long sys_mlock(uint64_t addr, uint64_t len, unsigned flags, int lock)
{
    if (flags & ~1u)                    /* MLOCK_ONFAULT */
        return -EINVAL;
    uint64_t start = addr & ~0xFFFUL, end;
    if (addr + len < addr)
        return -EINVAL;
    if (user_range(start, len + (addr - start), &end) < 0)
        return -ENOMEM;
    if (lock && !capable(CAP_IPC_LOCK) && !current->rlim[8].cur)
        return -EPERM;                  /* (a limit of 0: Linux's can_do_mlock) */
    if (lock && !capable(CAP_IPC_LOCK) && locked_bytes(current) + (end - start) > current->rlim[8].cur)
        return -ENOMEM;                 /* RLIMIT_MEMLOCK (what is locked already counted, roughly) */
    return lock_range(current, start, end, lock, lock && !(flags & 1));
}

static long sys_mlockall(int flags)
{
#ifdef ARCH_PPC_ABI                     /* (powerpc's are 0x2000 on) */
    flags = flags & 0x1FFF ? -1 : flags >> 13;
#endif
    if (!flags || (flags & ~7))         /* MCL_CURRENT, MCL_FUTURE, MCL_ONFAULT */
        return -EINVAL;
    if ((flags & 7) == 4)
        return -EINVAL;
    if (!capable(CAP_IPC_LOCK) && current->rlim[8].cur == 0)
        return -EPERM;
    struct proc *p = current;
    if ((flags & 1) && !capable(CAP_IPC_LOCK)) {    /* (all of it past RLIMIT_MEMLOCK: ENOMEM, Linux's mlockall) */
        uint64_t all = 0;
        for (struct vma *v = p->mm->vmas; v; v = v->next)
            all += v->end - v->start;
        if (all > p->rlim[8].cur)
            return -ENOMEM;
    }
    if (flags & 2)
        p->mm->lock_future = 1;
    if (flags & 1)
        for (struct vma *v = p->mm->vmas; v; v = v->next) {
            v->flags |= VMA_LOCKED;
            if (!(flags & 4) && v->prot && !(v->flags & VMA_IO) && !v->shared)
                for (uint64_t va = v->start; va < v->end; va += PAGE_SIZE)
                    if (uvm_fault_wait(p, va, lock_write(v)) == -ENOMEM)
                        return -ENOMEM;
        }
    return 0;
}

static long sys_munlockall(void)
{
    current->mm->lock_future = 0;
    for (struct vma *v = current->mm->vmas; v; v = v->next)
        v->flags &= ~VMA_LOCKED;
    return 0;
}

/* ---- membarrier: one CPU, so every barrier holds already ---- */

#define MEMBARRIER_SUPPORTED 0x7F       /* GLOBAL .. REGISTER_PRIVATE_EXPEDITED_SYNC_CORE */

static long sys_membarrier(int cmd, unsigned flags)
{
    struct proc *l = proc_leader(current);
    if (cmd == 0)                       /* MEMBARRIER_CMD_QUERY */
        return flags ? -EINVAL : MEMBARRIER_SUPPORTED;
    if (flags & ~1u)                    /* MEMBARRIER_CMD_FLAG_CPU */
        return -EINVAL;
    switch (cmd) {
    case 1:                             /* GLOBAL */
        return 0;
    case 4: case 16: case 64: case 256: /* the REGISTER_* commands */
        l->membarrier |= cmd;
        return 0;
    case 2:                             /* GLOBAL_EXPEDITED */
        return 0;
    case 8:                             /* PRIVATE_EXPEDITED */
    case 32:                            /* PRIVATE_EXPEDITED_SYNC_CORE */
    case 128:                           /* PRIVATE_EXPEDITED_RSEQ */
        return (l->membarrier & (cmd * 2)) ? 0 : -EPERM;
    }
    return -EINVAL;
}

/* ---- the rest of the file calls ---- */

/* preadv, pwritev (off -1 with the 2 forms: the file's own offset) */
static long sys_prwv(long fd, unsigned long iov, long count, int64_t off, int flags, int write)
{
    /* RWF_HIPRI, DSYNC, SYNC, NOWAIT: hints (the writes are synchronous,
       nothing waits that would not); RWF_APPEND and NOAPPEND are done */
    if (flags & ~0x3F)
        return -EOPNOTSUPP;
    if ((flags & (RWF_APPEND_K | RWF_NOAPPEND_K)) && write) {
        if ((flags & (RWF_APPEND_K | RWF_NOAPPEND_K)) == (RWF_APPEND_K | RWF_NOAPPEND_K))
            return -EINVAL;
        current->rwf = (uint8_t)(flags & (RWF_APPEND_K | RWF_NOAPPEND_K));
        long r = sys_prwv(fd, iov, count, off, flags & ~(RWF_APPEND_K | RWF_NOAPPEND_K), write);
        current->rwf = 0;
        return r;
    }
    if (off == -1)
        return sys_rwv(fd, iov, count, write);
    if (off < 0)
        return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (!seekable(f))
        return -ESPIPE;
    long r;
    struct seg *v = iov_segs(iov, count, &r);
    if (!v)
        return r;
    uint64_t pos = (uint64_t)off;
    r = rw_user(f, v, count, &pos, write);
    kfree(v);
    return r;
}

/* splice: between a pipe and a file, socket or pipe, through a kernel
   buffer. From a pipe, only what was written onward leaves the pipe. */
#define SPLICE_F_NONBLOCK 2

/* what splice reads and writes but pipes: files, disks, sockets, terminals
   and the memory devices; the rest (a directory, the event files) EINVAL
   at once. (It waited for the pipe's data first, for ever when none came.) */
static int spliceable(const struct file *f)
{
    switch (f->kind) {
    case FILE_INODE:
        return f->inode && (f->inode->mode & S_IFMT) == S_IFREG;
    case FILE_PIPE: case FILE_BLOCK: case FILE_SOCKET: case FILE_CONSOLE: case FILE_PTM:
    case FILE_NULL: case FILE_ZERO: case FILE_RANDOM: case FILE_FUSE:
        return 1;
    }
    return 0;
}

static long sys_splice(long fd_in, unsigned long off_in, long fd_out, unsigned long off_out, uint64_t len,
                       unsigned flags)
{
    if (flags & ~0xFu)                  /* MOVE, NONBLOCK, MORE, GIFT */
        return -EINVAL;
    struct file *in = fd_get(fd_in), *out = fd_get(fd_out);
    if (!in || !out)
        return -EBADF;
    if ((in->flags & O_ACCMODE) == O_WRONLY || (out->flags & O_ACCMODE) == 0)
        return -EBADF;
    int pin = in->kind == FILE_PIPE, pout = out->kind == FILE_PIPE;
    if (!pin && !pout)
        return -EINVAL;
    if ((pin && off_in) || (pout && off_out))
        return -ESPIPE;
    if (pin && pout && in->pipe == out->pipe)
        return -EINVAL;
    if ((off_in && in->kind != FILE_INODE && in->kind != FILE_BLOCK) ||
        (off_out && out->kind != FILE_INODE && out->kind != FILE_BLOCK))
        return -ESPIPE;
    if (!spliceable(in) || !spliceable(out) || (!pout && (out->flags & O_APPEND)))
        return -EINVAL;
    uint64_t pos_in = 0, pos_out = 0;
    if ((off_in && get_user(pos_in, off_in)) || (off_out && get_user(pos_out, off_out)))
        return -EFAULT;
    if ((off_in && (int64_t)pos_in < 0) || (off_out && (int64_t)pos_out < 0))
        return -EINVAL;
    uint64_t *pin_pos = off_in ? &pos_in : &in->off, *pout_pos = off_out ? &pos_out : &out->off;
    if (len == 0)
        return 0;
    int nb = (flags & SPLICE_F_NONBLOCK) != 0;
    uint64_t chunk = len < 65536 ? len : 65536;
    char *buf = kmalloc(chunk);
    if (!buf)
        return -ENOMEM;
    long r;
    if (pin) {
        r = pipe_wait_data(in->pipe, nb || (in->flags & O_NONBLOCK));
        if (r > 0) {
            uint64_t n = pipe_peek(in->pipe, buf, chunk);
            if (pout) {
                long room = pipe_wait_room(out->pipe, nb || (out->flags & O_NONBLOCK));
                r = room < 0 ? room : pipe_write(out->pipe, buf, n < (uint64_t)room ? n : (uint64_t)room, 1);
            } else {
                r = file_write(out, buf, n, pout_pos);
            }
            if (r > 0)
                pipe_read(in->pipe, buf, (uint64_t)r, 1);      /* now it has gone */
        }
    } else {
        long room = pipe_wait_room(out->pipe, nb || (out->flags & O_NONBLOCK));
        r = room;
        if (room > 0) {
            r = file_read(in, buf, chunk < (uint64_t)room ? chunk : (uint64_t)room, pin_pos);
            if (r > 0)
                r = pipe_write(out->pipe, buf, (uint64_t)r, 0);
        }
    }
    kfree(buf);
    if ((off_in && put_user(pos_in, off_in)) || (off_out && put_user(pos_out, off_out)))
        return -EFAULT;
    return r;
}

/* tee: one pipe's contents into another, the first keeping them */
static long sys_tee(long fd_in, long fd_out, uint64_t len, unsigned flags)
{
    if (flags & ~0xFu)
        return -EINVAL;
    struct file *in = fd_get(fd_in), *out = fd_get(fd_out);
    if (!in || !out)
        return -EBADF;
    if (in->kind != FILE_PIPE || out->kind != FILE_PIPE || in->pipe == out->pipe ||
        (in->flags & O_ACCMODE) == O_WRONLY || (out->flags & O_ACCMODE) == 0)
        return -EINVAL;
    if (len == 0)
        return 0;
    return pipe_tee(in->pipe, out->pipe, len, (flags & SPLICE_F_NONBLOCK) != 0);
}

/* user memory into a pipe: what there is room for, waiting only while it is
   full (it waited until all was in: a program that reads the pipe itself
   afterwards never got there) */
static long vmsplice_in(struct pipe *pp, const struct seg *v, long cnt, uint64_t total, int nb)
{
    uint64_t done = 0;
    char *buf = kmalloc(total < 65536 ? total : 65536);
    if (!buf)
        return -ENOMEM;
    long r;
    do {
        r = pipe_wait_room(pp, nb);
        uint64_t most = r > 0 && (uint64_t)r < total ? (uint64_t)r : total;
        while (r > 0 && done < most) {
            uint64_t n = most - done < 65536 ? most - done : 65536;
            r = seg_copy(v, cnt, done, buf, n, 0) ? -EFAULT : pipe_write(pp, buf, n, 1);
            if (r > 0)
                done += (uint64_t)r;
        }
    } while (r == -EAGAIN && !done && !nb);     /* (another writer took the room) */
    kfree(buf);
    return done ? (long)done : r;
}

/* vmsplice: user memory into a pipe (its write end), or out of it */
static long sys_vmsplice(long fd, uint64_t iov, uint64_t count, unsigned flags)
{
    if (flags & ~0xFu)
        return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_PIPE)
        return -EBADF;
    long r;
    struct seg *v = iov_segs(iov, (long)count, &r);
    if (!v)
        return r;
    uint64_t total = 0;
    for (uint64_t i = 0; i < count; i++)
        total += v[i].len;
    int nb = (flags & SPLICE_F_NONBLOCK) || (f->flags & O_NONBLOCK);
    if (total == 0)
        r = 0;
    else if ((f->flags & O_ACCMODE) != 0)
        r = vmsplice_in(f->pipe, v, (long)count, total, nb);
    else if ((r = pipe_wait_data(f->pipe, nb)) > 0)
        r = rw_user(f, v, (long)count, &f->off, 0);
    kfree(v);
    return r;
}

/* get_robust_list: one's own, or another's one could trace */
static long sys_get_robust_list(int pid, unsigned long head, unsigned long len)
{
    struct proc *p = pid ? proc_find_user(pid) : current;
    if (!p || p->state == P_UNUSED)
        return -ESRCH;
    if (p != current && !ptrace_may_access(p))     /* (Linux's PTRACE_MODE_READ: a setuid program's
                                                       real uid is its caller's, the second audit) */
        return -EPERM;
    uint8_t h[UWORD], n[UWORD];
    put_word(h, p->robust_head);
    put_word(n, 3 * UWORD);
    if (copy_to_user(head, h, UWORD) || copy_to_user(len, n, UWORD))
        return -EFAULT;
    return 0;
}

/* close_range: close (or mark close-on-exec) first..last */
static long sys_close_range(unsigned first, unsigned last, unsigned flags)
{
    if (flags & ~6u)                    /* CLOSE_RANGE_UNSHARE 2, CLOEXEC 4 */
        return -EINVAL;
    if (first > last)
        return -EINVAL;
    if (flags & 2) {
        long r = proc_unshare(0x400);   /* CLONE_FILES */
        if (r < 0)
            return r;
    }
    for (unsigned fd = first; fd <= last && fd < (unsigned)current->fdt->max; fd++) {
        if (!current->fdt->files[fd])
            continue;
        if (flags & 4)
            current->fdt->cloexec[fd] = 1;
        else
            sys_close(fd);
    }
    return 0;
}

/* openat2's resolve flags that are looked at here (the others, no symlink,
   no magic link, no other mount: fs/ramfs.c's walk) */
#define RESOLVE_BENEATH       0x08
#define RESOLVE_IN_ROOT       0x10
#define RESOLVE_CACHED        0x20

/* openat2: openat's flags and mode in a structure, with resolve flags.
   RESOLVE_IN_ROOT is chroot for the lookup (the start directory is the
   root for it, ".." and absolute links included); RESOLVE_BENEATH is the
   same lookup, with absolute paths and ".." above the start refused. */
static long sys_openat2(long dirfd, unsigned long path, unsigned long how, uint64_t size)
{
    if (size < 24 || size > 4096)
        return size > 4096 ? -E2BIG : -EINVAL;
    uint64_t h[3];
    if (copy_from_user(h, how, sizeof h))
        return -EFAULT;
    if (size > sizeof h) {
        long e = tail_zero(how + sizeof h, size - sizeof h);
        if (e)
            return e;
    }
    uint64_t flags = h[0], mode = h[1], resolve = h[2];
    if (flags >> 32)
        return -EINVAL;
    flags = oflags_in((uint32_t)flags);
    if (flags & ~(uint64_t)037777777)
        return -EINVAL;
    if (mode & ~(uint64_t)07777)
        return -EINVAL;
    if (mode && !(flags & 0100))        /* a mode only with O_CREAT */
        return -EINVAL;
    if (resolve & ~(uint64_t)0x3F)
        return -EINVAL;
    if ((resolve & RESOLVE_BENEATH) && (resolve & RESOLVE_IN_ROOT))
        return -EINVAL;
    if ((resolve & RESOLVE_CACHED) && (flags & (0100 | 01000 | 020000000)))
        return -EAGAIN;                 /* O_CREAT, O_TRUNC, O_TMPFILE: never from the cache */
    if (!(path = user_path(path, 0)))
        return upath_err();
    const char *p = (const char *)path;
    struct path dir;
    int r = at_dir(dirfd, (*p == '/' && (resolve & (RESOLVE_BENEATH | RESOLVE_IN_ROOT))) ?
                          (uint64_t)(unsigned long)"." : path, &dir);
    if (r < 0)
        return r;
    if (resolve & RESOLVE_BENEATH) {
        if (*p == '/')
            return -EXDEV;
        int depth = 0;                  /* ".." above the start, literally */
        for (const char *c = p; *c;) {
            const char *e = c;
            while (*e && *e != '/')
                e++;
            if (e - c == 2 && c[0] == '.' && c[1] == '.') {
                if (--depth < 0)
                    return -EXDEV;
            } else if (e - c > 0 && !(e - c == 1 && c[0] == '.')) {
                depth++;
            }
            c = *e ? e + 1 : e;
        }
    }
    current->real_root = current->root;     /* (a thread's chroot meanwhile changes that one) */
    current->root_lent = 1;
    if (resolve & (RESOLVE_BENEATH | RESOLVE_IN_ROOT))
        current->root = dir;
    current->walk_resolve = (uint32_t)resolve;  /* (kept by the walk itself: fs/ramfs.c) */
    long fd = open_at(dirfd, path, (int)flags, (uint32_t)mode);
    current->walk_resolve = 0;
    current->root = current->real_root;
    current->root_lent = 0;
    return fd;
}

/* fchmodat2: fchmodat with flags (a symlink's own mode cannot change) */
static long sys_fchmodat2(long dirfd, unsigned long path, uint32_t mode, int flags)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
        return -EINVAL;
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path p;
    if (!*(const char *)path) {
        if (!(flags & AT_EMPTY_PATH))
            return -ENOENT;
        if ((int)dirfd == AT_FDCWD) {
            p = current->cwd;           /* ("" from AT_FDCWD: the working directory) */
        } else {
            struct file *f = fd_get_raw(dirfd);
            if (!f)
                return -EBADF;
            if (!f->inode)
                return -EBADF;
            p = (struct path){ f->mnt, f->inode };
        }
    } else {
        struct path dir;
        int r = at_dir(dirfd, path, &dir);
        if (r < 0)
            return r;
        r = (flags & AT_SYMLINK_NOFOLLOW) ? fs_lookup_path_nofollow(dir, (const char *)path, &p)
                                          : fs_lookup_path(dir, (const char *)path, &p);
        if (r < 0)
            return r;
    }
    if ((p.ip->mode & S_IFMT) == S_IFLNK)
        return -EOPNOTSUPP;
    return do_chmod(p, mode);
}

/* utime: the access and modification times, in whole seconds */
static long sys_utimensat(long dirfd, unsigned long path, unsigned long times, int flags)
{
    int64_t t[4];                       /* copied in first, as Linux */
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
        return -EINVAL;
    if (times && copy_from_user(t, times, sizeof t))
        return -EFAULT;
    return set_file_times(dirfd, path, times ? t : 0, flags);
}

/* utimes, futimesat: microseconds (a NULL path: the descriptor's file) */
static long sys_futimesat(long dirfd, unsigned long path, unsigned long times)
{
    int64_t t[4];
    if (times && copy_from_user(t, times, sizeof t))
        return -EFAULT;
    if (times && (t[1] < 0 || t[1] > 999999 || t[3] < 0 || t[3] > 999999))
        return -EINVAL;
    if (times) {
        t[1] *= 1000;
        t[3] *= 1000;
    }
    return set_file_times(dirfd, path, times ? t : 0, 0);
}

static long sys_utime(unsigned long path, unsigned long times)
{
    if (!(path = user_path(path, 0)))
        return upath_err();
    struct path p;
    int r = fs_lookup_path(current->cwd, (const char *)path, &p);
    if (r < 0 || (r = mount_writable(p)) < 0)
        return r;
    struct inode *ip = p.ip;
    if (times) {
        int64_t t[2];                   /* struct utimbuf: actime, modtime */
        if (copy_from_user(t, times, sizeof t))
            return -EFAULT;
        if (!owner_or_root(ip))
            return -EPERM;
        ip->atime = (uint64_t)t[0];
        ip->mtime = (uint64_t)t[1];
        ip->atime_ns = ip->mtime_ns = 0;
    } else {
        if (!owner_or_root(ip) && may(ip, 2) < 0)
            return -EACCES;
        struct timespec_k ts;
        now(0, &ts);
        ip->atime = ip->mtime = (uint64_t)ts.sec;
        ip->atime_ns = ip->mtime_ns = (uint32_t)ts.nsec;
    }
    fs_changed(ip);
    return 0;
}

/* getdents: the old record, made in place from getdents64's (the same
   size: d_type moves from before the name to the record's last byte) */
static void dirents_old(char *buf, uint64_t r)
{
    for (uint64_t pos = 0; pos < r;) {
        uint8_t *e = (uint8_t *)(buf + pos);
        uint64_t ino = *(uint64_t *)e, off = *(uint64_t *)(e + 8);
        uint16_t reclen = *(uint16_t *)(e + 16);
        uint8_t type = e[18];
        size_t len = strlen((const char *)e + 19);
        memmove(e + 2 * UWORD + 2, e + 19, len + 1);
        put_word(e, ino);
        put_word(e + UWORD, off);
        *(uint16_t *)(e + 2 * UWORD) = reclen;
        e[reclen - 1] = type;
        pos += reclen;
    }
}

static long sys_getdents_old(long fd, unsigned long buf, uint64_t n)
{
    return do_getdents(fd, buf, n, 1);
}

#ifndef ARCH_FADV_LAST2
#define ARCH_FADV_LAST2 4               /* POSIX_FADV_DONTNEED, and NOREUSE after it */
#endif

/* readahead (advice -1) and fadvise64: hints, checked and taken */
static long sys_advise(long fd, int64_t off, int64_t len, int advice)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (advice < 0) {                   /* readahead */
        if (f->kind != FILE_INODE || (f->inode->mode & S_IFMT) != S_IFREG ||
            (f->flags & O_ACCMODE) == O_WRONLY)
            return -EINVAL;
        return 0;
    }
    if (f->kind == FILE_PIPE)
        return -ESPIPE;
    if ((advice > 3 && advice != ARCH_FADV_LAST2 && advice != ARCH_FADV_LAST2 + 1) || len < 0)
        return -EINVAL;
    (void)off;
    return 0;
}

/* fsync, fdatasync: the file's own mapped pages, then every dirty block
   and the disks' caches. Not sync(2): the other processes' mappings are
   not this file's (and a FUSE server syncing its disk would otherwise
   write a mapping of its own filesystem into itself, and wait on itself). */
void ext2_discard_commit_all(void);      /* (fs/ext2.c) */

static long sys_fsync(long fd, int datasync)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    switch (f->kind) {                  /* (what has no fsync on Linux: EINVAL) */
    case FILE_PIPE: case FILE_SOCKET: case FILE_NULL: case FILE_ZERO: case FILE_RANDOM:
    case FILE_CONSOLE: case FILE_PTM: case FILE_EVENTFD: case FILE_TIMERFD: case FILE_SIGNALFD:
    case FILE_EPOLL: case FILE_INOTIFY: case FILE_PIDFD:
        return -EINVAL;
    }
    struct inode *ip = f->kind == FILE_INODE ? f->inode : 0;
    int w = ip ? fs_writeback(ip) : 0;
    if (!w && ip && ip->ops && ip->ops->fsync)
        w = ip->ops->fsync(ip, datasync);       /* (fuse: the server writes its own out) */
    int r = bsync();
    int fl = blk_flush_all(0);
    ext2_discard_commit_all();          /* (-o discard: what was freed, told now that it is written) */
    return w ? w : r ? r : fl;
}

/* sync_file_range: the file's cached pages go to the disk */

static long sys_sync_file_range(long fd, int64_t off, int64_t n, unsigned flags)
{
    if (flags & ~7u)
        return -EINVAL;
    if (off < 0 || n < 0)
        return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind == FILE_PIPE || f->kind == FILE_SOCKET ||
        (f->inode && (f->inode->mode & S_IFMT) == S_IFIFO))
        return -ESPIPE;
    if (f->kind != FILE_INODE || ((f->inode->mode & S_IFMT) != S_IFREG &&
                                  (f->inode->mode & S_IFMT) != S_IFDIR))
        return -ESPIPE;                 /* (a device too, /dev/null: Linux's ksys_sync_file_range) */
    if (flags & 2)                      /* SYNC_FILE_RANGE_WRITE */
        fs_writeback(f->inode);
    return 0;
}

/* sendmmsg, recvmmsg: sendmsg or recvmsg over a vector of struct mmsghdr
   (a msghdr, then msg_len); a later failure ends the count, a first one
   is the result. recvmmsg's timeout is looked at after each datagram. */
static long sys_mmsg(long fd, unsigned long vec, unsigned vlen, int flags, unsigned long timeout, int recv)
{
    if (vlen > 1024)
        vlen = 1024;
    /* the vector is checked first: a datagram taken is not put back if its
       msg_len cannot be written (each msghdr is net/socket.c's to read) */
    if (!user_ok(vec, (uint64_t)vlen * MMSGHDR_SIZE))
        return -EFAULT;
    uint64_t deadline = 0;
    if (recv && timeout) {
        int64_t t[2];
        if (copy_from_user(t, timeout, sizeof t))
            return -EFAULT;
        if (t[0] < 0 || t[1] < 0 || t[1] >= 1000000000)
            return -EINVAL;
        deadline = ticks + ticks_for(t[0], t[1]);
    }
    unsigned i;
    for (i = 0; i < vlen; i++) {
        int fl = flags & ~0x10000;      /* MSG_WAITFORONE */
        if (recv && i > 0 && (flags & 0x10000))
            fl |= 0x40;                 /* MSG_DONTWAIT */
        long r = sys_msg(fd, vec + (uint64_t)i * MMSGHDR_SIZE, fl, recv);
        if (r < 0) {
            if (i == 0)
                return r;
            break;
        }
        uint32_t n = (uint32_t)r;
        if (put_user(n, vec + (uint64_t)i * MMSGHDR_SIZE + MSGHDR_SIZE)) {
            if (i == 0)
                return -EFAULT;
            break;
        }
        if (deadline_passed(deadline)) {
            i++;
            break;
        }
    }
    return i;
}

/* vhangup: the controlling terminal hangs up (root): its session leader
   and foreground group get SIGHUP and SIGCONT, and its session loses it */
static long sys_vhangup(void)
{
    if (!capable(CAP_SYS_TTY_CONFIG))
        return -EPERM;
    struct tty *t = proc_leader(current)->ctty;
    if (!t)
        return 0;
    int fg = t->fg_pgrp, sid = t->sid;
    if (fg > 0) {
        signal_send_group(fg, SIGHUP);
        signal_send_group(fg, SIGCONT);
    }
    struct proc *s = sid > 0 ? proc_find(sid) : 0;
    if (s && s->state != P_ZOMBIE && s->pgid != fg) {
        signal_send_process(s, SIGHUP);
        signal_send_process(s, SIGCONT);
    }
    for (int i = 0; i < proc_hi; i++)
        if (procs[i].state != P_UNUSED && procs[i].ctty == t)
            procs[i].ctty = 0;
    t->sid = 0;
    t->fg_pgrp = 0;
    return 0;
}

/* kcmp: do two processes share a resource: 0 yes, 1 or 2 an order, 3 not */
static long sys_kcmp(int pid1, int pid2, int type, uint64_t idx1, uint64_t idx2)
{
    struct proc *a = proc_find_user(pid1), *b = proc_find_user(pid2);
    if (!a || !b || a->state == P_UNUSED || b->state == P_UNUSED ||
        a->state == P_ZOMBIE || b->state == P_ZOMBIE)
        return -ESRCH;
    if (!ptrace_may_access(a) || !ptrace_may_access(b))   /* (as Linux's: ptrace access to both) */
        return -EPERM;
    const void *x, *y;
    switch (type) {
    case 0:                             /* KCMP_FILE */
        if (!a->fdt || !b->fdt || idx1 >= (unsigned long)a->fdt->max || idx2 >= (unsigned long)b->fdt->max || !a->fdt->files[idx1] || !b->fdt->files[idx2])
            return -EBADF;
        x = a->fdt->files[idx1];
        y = b->fdt->files[idx2];
        break;
    case 1: x = a->mm; y = b->mm; break;            /* KCMP_VM */
    case 2: x = a->fdt; y = b->fdt; break;          /* KCMP_FILES */
    case 4: x = a->sighand; y = b->sighand; break;  /* KCMP_SIGHAND */
    case 3:                             /* KCMP_FS: cwd, root and umask shared (CLONE_FS) */
        x = (const void *)(unsigned long)a->fs_group; y = (const void *)(unsigned long)b->fs_group; break;
    case 5: x = a; y = b; break;        /* KCMP_IO: never shared here */
    case 6: x = (const void *)(unsigned long)(uint64_t)a->tgid; y = (const void *)(unsigned long)(uint64_t)b->tgid; break;
    default: return -EINVAL;
    }
    return x == y ? 0 : x < y ? 1 : 2;
}

/* copy_file_range: between two regular files, through a kernel buffer */
static long sys_copy_file_range(long in_fd, unsigned long in_offp, long out_fd, unsigned long out_offp,
                                uint64_t len, unsigned flags)
{
    if (flags)
        return -EINVAL;
    struct file *in = fd_get(in_fd), *out = fd_get(out_fd);
    if (!in || !out)
        return -EBADF;
    /* (the kinds first, then the modes: as Linux, a pipe is EINVAL) */
    if (in->kind != FILE_INODE || out->kind != FILE_INODE)
        return -EINVAL;
    if ((in->inode->mode & S_IFMT) == S_IFDIR || (out->inode->mode & S_IFMT) == S_IFDIR)
        return -EISDIR;
    if ((in->inode->mode & S_IFMT) != S_IFREG || (out->inode->mode & S_IFMT) != S_IFREG)
        return -EINVAL;
    if ((in->flags & O_ACCMODE) == O_WRONLY || (out->flags & O_ACCMODE) == 0)
        return -EBADF;
    if (out->flags & O_APPEND)
        return -EBADF;
    uint64_t ioff = in->off, ooff = out->off;
    if ((in_offp && get_user(ioff, in_offp)) || (out_offp && get_user(ooff, out_offp)))
        return -EFAULT;
    if ((int64_t)ioff < 0 || (int64_t)ooff < 0)
        return -EINVAL;
    if (ioff + len < ioff || ooff + len < ooff)
        return -EOVERFLOW;              /* (Linux's generic_copy_file_checks) */
    if (ooff >= (uint64_t)INT64_MAX && len)
        return -EFBIG;
    if (len > (uint64_t)INT64_MAX - ooff)
        len = (uint64_t)INT64_MAX - ooff;       /* (up to a file's largest: generic_write_check_limits) */
    if (in->inode == out->inode && ioff < ooff + len && ooff < ioff + len)
        return -EINVAL;                 /* overlapping ranges of one file */
    char *buf = kmalloc(16384);
    if (!buf)
        return -ENOMEM;
    if (len)
        file_kill_privs(out->inode, 0);
    long done = 0;
    while ((uint64_t)done < len) {
        uint64_t want = len - (uint64_t)done < 16384 ? len - (uint64_t)done : 16384;
        long r = fs_read(in->inode, ioff, buf, want);
        if (r <= 0) {
            if (r < 0 && !done)
                done = r;
            break;
        }
        long w = fs_write(out->inode, ooff, buf, (uint64_t)r);
        if (w < 0) {
            if (!done)
                done = w;
            break;
        }
        ioff += (uint64_t)w;
        ooff += (uint64_t)w;
        done += w;
        if (w < r || syscall_break() == 2)
            break;
    }
    if (done > 0) {
        fsn_read(in);
        fsn_inode(out->inode, FSN_MODIFY);
    }
    kfree(buf);
    if (done > 0) {
        if (!in_offp)
            in->off = ioff;
        if (!out_offp)
            out->off = ooff;
        if ((in_offp && put_user(ioff, in_offp)) || (out_offp && put_user(ooff, out_offp)))
            return -EFAULT;
    }
    return done;
}

/* fallocate. Mode 0 makes the file at least off + len long (its blocks
   are not reserved ahead: they come as it is written); KEEP_SIZE leaves
   the length. PUNCH_HOLE (with KEEP_SIZE) frees the blocks of the range,
   which then reads as zeros; ZERO_RANGE zeroes it (on an extent-mapped
   file, as ext4). The flags are checked as Linux (6.13 on) checks them:
   one mode, and KEEP_SIZE with those that take it. COLLAPSE_RANGE,
   INSERT_RANGE, UNSHARE_RANGE and WRITE_ZEROES: not done (EOPNOTSUPP). */
#define FALLOC_FL_KEEP_SIZE      0x01
#define FALLOC_FL_PUNCH_HOLE     0x02
#define FALLOC_FL_COLLAPSE_RANGE 0x08
#define FALLOC_FL_ZERO_RANGE     0x10
#define FALLOC_FL_INSERT_RANGE   0x20
#define FALLOC_FL_UNSHARE_RANGE  0x40
#define FALLOC_FL_WRITE_ZEROES   0x80

static long sys_fallocate(long fd, int mode, int64_t off, int64_t len)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (off < 0 || len <= 0)
        return -EINVAL;
    int keep = mode & FALLOC_FL_KEEP_SIZE;
    switch (mode & ~FALLOC_FL_KEEP_SIZE) {
    case 0:
    case FALLOC_FL_UNSHARE_RANGE:
    case FALLOC_FL_ZERO_RANGE:
        break;
    case FALLOC_FL_PUNCH_HOLE:
        if (!keep)
            return -EOPNOTSUPP;
        break;
    case FALLOC_FL_COLLAPSE_RANGE:
    case FALLOC_FL_INSERT_RANGE:
    case FALLOC_FL_WRITE_ZEROES:
        if (keep)
            return -EOPNOTSUPP;
        break;
    default:
        return -EOPNOTSUPP;
    }
    if ((f->flags & O_ACCMODE) == 0)
        return -EBADF;
    if (f->kind != FILE_INODE)
        return f->kind == FILE_PIPE ? -ESPIPE : -ENODEV;
    struct inode *ip = f->inode;
    if ((ip->mode & S_IFMT) == S_IFIFO)
        return -ESPIPE;
    if ((ip->mode & S_IFMT) == S_IFDIR)
        return -EISDIR;
    if ((ip->mode & S_IFMT) != S_IFREG)
        return -ENODEV;
    if ((uint64_t)off + (uint64_t)len > (1ULL << 62))
        return -EFBIG;
    if (mode & (FALLOC_FL_COLLAPSE_RANGE | FALLOC_FL_INSERT_RANGE | FALLOC_FL_UNSHARE_RANGE |
                FALLOC_FL_WRITE_ZEROES))
        return -EOPNOTSUPP;
    uint64_t end = (uint64_t)off + (uint64_t)len;
    if ((ip->seals & F_SEAL_GROW) && !keep && end > ip->size)
        return -EPERM;
    if (!keep && end > ip->size && !fsize_ok(end))
        return -EFBIG;
    if ((ip->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) && (mode & (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE)))
        return -EPERM;
    int r = 0;
    file_kill_privs(ip, 0);
    if (mode & (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE))
        r = fs_punch(ip, (uint64_t)off, (uint64_t)len, (mode & FALLOC_FL_ZERO_RANGE) != 0);
    if (r == 0 && !(mode & FALLOC_FL_KEEP_SIZE) && end > ip->size)
        r = fs_truncate(ip, end);
    if (r == 0)
        fsn_inode(ip, FSN_MODIFY);
    return r;
}

/* ---- extended attributes: fs/xattr.c checks and keeps them; here the
   twelve calls (path, l* without following, f* by descriptor) and the
   four *xattrat ones, their arguments taken as Linux takes them ---- */

/* an attribute's name: 1 to 255 bytes */
static int xattr_name(unsigned long uname, char *name)
{
    long n = uvm_strncpy(current, name, uname, XATTR_NAME_MAX + 1);   /* (once: ticket 0020) */
    if (n < 0)
        return uvm_range_ok(current, uname, XATTR_NAME_MAX + 1) ? -ERANGE : -EFAULT;
    if (n == 0)
        return -ERANGE;
    return 0;
}

/* the file: path from dirfd (at_flags: AT_SYMLINK_NOFOLLOW, AT_EMPTY_PATH),
   or with path 0 the file open as dirfd; a pipe or socket: p->ip = 0 */
static int xattr_path(long dirfd, unsigned long path, int at_flags, struct path *p)
{
    p->mnt = 0;
    p->ip = 0;
    if (path && !(path = user_path(path, 3)))   /* (slot 3: fsconfig's key and value are in 0 and 1) */
        return upath_err();
    if (!path || !*(const char *)path) {
        if (path && !(at_flags & AT_EMPTY_PATH))
            return -ENOENT;
        if ((int)dirfd == AT_FDCWD) {
            *p = current->cwd;
            return 0;
        }
        struct file *f = path ? fd_get_raw(dirfd) : fd_get(dirfd);  /* (fgetxattr: not O_PATH) */
        if (!f)
            return -EBADF;
        p->mnt = f->mnt;
        p->ip = f->kind == FILE_PIPE || f->kind == FILE_SOCKET ? 0 : f->inode;
        return p->ip || f->kind == FILE_PIPE || f->kind == FILE_SOCKET ? 0 : -EOPNOTSUPP;
    }
    struct path dir;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    return (at_flags & AT_SYMLINK_NOFOLLOW) ? fs_lookup_path_nofollow(dir, (const char *)path, p)
                                            : fs_lookup_path(dir, (const char *)path, p);
}

/* the place a path names from dirfd, for the mount calls (fs/mount.c) */
int path_at(long dirfd, uint64_t path, int at_flags, struct path *p)
{
    if (!path)
        return -EFAULT;
    int r = xattr_path(dirfd, path, at_flags, p);
    if (r == 0 && !p->ip)
        return -EINVAL;                 /* (a pipe, a socket) */
    if (r == 0 && !p->mnt)
        p->mnt = mount_find(p->ip);
    return r;
}

/* the same, as an inode */
static int xattr_file(long dirfd, uint64_t path, int at_flags, struct inode **ip)
{
    struct path p;
    int r = xattr_path(dirfd, path, at_flags, &p);
    *ip = p.ip;
    return r;
}

/* security.capability: a version 2 value, or version 3 (taken as 2 when
   its root id is 0, the only user namespace here); else -EINVAL */
static long caps_value(uint8_t *v, size_t size)
{
    uint32_t magic;
    if (size < 4)
        return -EINVAL;
    memcpy(&magic, v, 4);
    magic = to_le32(magic);
    uint32_t rev = magic & 0xFF000000;
    if (rev == 0x02000000 && size == 20)
        return 20;
    if (rev == 0x03000000 && size == 24) {
        uint32_t rootid;
        memcpy(&rootid, v + 20, 4);
        if (rootid != 0)
            return -EINVAL;
        magic = to_le32((magic & ~0xFF000000u) | 0x02000000);
        memcpy(v, &magic, 4);
        return 20;
    }
    return -EINVAL;
}

static long do_setxattr(long dirfd, uint64_t path, int at_flags, uint64_t uname, unsigned long value,
                        uint64_t size, int flags)
{
    if (flags & ~(XATTR_CREATE | XATTR_REPLACE))
        return -EINVAL;
    char name[XATTR_NAME_MAX + 1];
    int r = xattr_name(uname, name);
    if (r < 0)
        return r;
    if (size > XATTR_SIZE_MAX)
        return -E2BIG;
    uint8_t *v = kmalloc(size ? size : 1);
    if (!v)
        return -ENOMEM;
    if (copy_from_user(v, value, size)) {
        kfree(v);
        return -EFAULT;
    }
    if (strcmp(name, "security.capability") == 0) {
        long n = caps_value(v, size);
        if (n < 0) {
            kfree(v);
            return n;
        }
        size = (uint64_t)n;
    }
    struct path p;
    r = xattr_path(dirfd, path, at_flags, &p);
    if (r == 0 && p.ip)
        r = mount_writable(p);
    if (r == 0)
        r = p.ip ? xattr_set(p.ip, name, v, size, flags) : xattr_anon(name, 1);
    kfree(v);
    return r;
}

static long do_getxattr(long dirfd, uint64_t path, int at_flags, uint64_t uname, unsigned long value,
                        uint64_t size)
{
    char name[XATTR_NAME_MAX + 1];
    int r = xattr_name(uname, name);
    if (r < 0)
        return r;
    if (size > XATTR_SIZE_MAX)
        size = XATTR_SIZE_MAX;
    struct inode *ip;
    if ((r = xattr_file(dirfd, path, at_flags, &ip)) < 0)
        return r;
    if (!ip)
        return xattr_anon(name, 0);
    char *v = size ? kmalloc(size) : 0;
    if (size && !v)
        return -ENOMEM;
    long n = xattr_get(ip, name, v, size);
    if (n > 0 && size && copy_to_user(value, v, (uint64_t)n))
        n = -EFAULT;
    kfree(v);
    return n;
}

static long do_listxattr(long dirfd, uint64_t path, int at_flags, unsigned long list, uint64_t size)
{
    if (size > XATTR_LIST_MAX)
        size = XATTR_LIST_MAX;
    struct inode *ip;
    int r = xattr_file(dirfd, path, at_flags, &ip);
    if (r < 0)
        return r;
    if (!ip)
        return 0;
    char *v = size ? kmalloc(size) : 0;
    if (size && !v)
        return -ENOMEM;
    long n = xattr_list(ip, v, size);
    if (n > 0 && size && copy_to_user(list, v, (uint64_t)n))
        n = -EFAULT;
    kfree(v);
    return n;
}

static long do_removexattr(long dirfd, uint64_t path, int at_flags, uint64_t uname)
{
    char name[XATTR_NAME_MAX + 1];
    int r = xattr_name(uname, name);
    if (r < 0)
        return r;
    struct path p;
    if ((r = xattr_path(dirfd, path, at_flags, &p)) < 0 || (p.ip && (r = mount_writable(p)) < 0))
        return r;
    return p.ip ? xattr_set(p.ip, name, 0, 0, 0) : xattr_anon(name, 1);
}

/* the *xattrat calls: struct xattr_args { u64 value; u32 size, flags; } */
static long xattr_at(uint64_t which, long dirfd, uint64_t path, unsigned at_flags, uint64_t a3,
                     unsigned long uargs, uint64_t usize)
{
    if (at_flags & ~(unsigned)(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
        return -EINVAL;
    if (which == __NR_listxattrat)      /* listxattrat(dfd, path, flags, list, size) */
        return do_listxattr(dirfd, path, (int)at_flags, a3, uargs);
    if (which == __NR_removexattrat)    /* removexattrat(dfd, path, flags, name) */
        return do_removexattr(dirfd, path, (int)at_flags, a3);
    struct { uint64_t value; uint32_t size, flags; } args = { 0, 0, 0 };
    if (usize < sizeof args || usize > 4096)
        return -EINVAL;
    if (copy_from_user(&args, uargs, sizeof args))
        return -EFAULT;
    if (usize > sizeof args) {          /* a larger struct's unknown parts must be 0 */
        long e = tail_zero(uargs + sizeof args, usize - sizeof args);
        if (e)
            return e;
    }
    if (which == __NR_setxattrat)
        return do_setxattr(dirfd, path, (int)at_flags, a3, args.value, args.size, (int)args.flags);
    if (args.flags)
        return -EINVAL;
    return do_getxattr(dirfd, path, (int)at_flags, a3, args.value, args.size);
}

static long sys_sched_getaffinity(int pid, uint64_t size, unsigned long mask)
{
    if (size * 8 < (uint64_t)ncpu || (size & (UWORD - 1)) || !size)
        return -EINVAL;
    long err;
    struct proc *q = sched_target(pid, 0, &err);
    if (!q)
        return err;
    uint64_t online = ncpu >= 64 ? ~0ULL : (1ULL << ncpu) - 1;
    uint64_t m = ubits(q->cpus_allowed ? q->cpus_allowed : online);
    if (size > 8)
        size = 8;                       /* (the bytes it returns: the rest is not its) */
    return copy_to_user(mask, &m, size) ? -EFAULT : (long)size;
}

#define GRND_NONBLOCK 1
#define GRND_RANDOM   2
#define GRND_INSECURE 4

static long sys_getrandom(uint64_t buf, uint64_t n, unsigned flags)
{
    if ((flags & ~(unsigned)(GRND_NONBLOCK | GRND_RANDOM | GRND_INSECURE)) ||
        (flags & (GRND_RANDOM | GRND_INSECURE)) == (GRND_RANDOM | GRND_INSECURE))
        return -EINVAL;
    if (n > 0x7FFFF000)
        n = 0x7FFFF000;
    uint8_t k[256];                     /* (a part at a time: what was given before a fault counts) */
    uint64_t done = 0;
    while (done < n) {
        if (done && done % 4096 == 0 && syscall_break())
            break;                      /* (a signal: what was made so far) */
        uint64_t m = n - done < sizeof k ? n - done : sizeof k;
        random_bytes(k, m);
        if (copy_to_user(buf + done, k, m))
            return done ? (long)done : -EFAULT;
        done += m;
    }
    memset(k, 0, sizeof k);
    return (long)done;
}

/* trace=NAME on the kernel command line: log the failing syscalls of
   programs called NAME ("all" for every program). */
const char *trace_name;

static long dispatch(struct trapframe *tf);

/* the bytes a write asked to write (a short write is a full buffer, as
   EAGAIN: an edge-triggered program waits for EPOLLOUT next); 0: unknown */
static uint64_t write_asked(uint64_t nr, uint64_t a1, uint64_t a2)
{
    uint64_t iov = a1, cnt = a2;
    if (nr == __NR_write || nr == __NR_sendto)
        return a2;
    if (UWORD != 8)
        return 0;                       /* (the layouts below are the 64-bit ABI's) */
    if (nr == __NR_sendmsg) {
        uint64_t m[4];                  /* name, namelen, iov, iovlen */
        if (copy_from_user(m, a1, sizeof m))
            return 0;
        iov = m[2], cnt = m[3];
    } else if (nr != __NR_writev) {
        return 0;
    }
    if (cnt > 64)
        return 0;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < cnt; i++) {
        uint64_t v[2];
        if (copy_from_user(v, iov + i * 16, sizeof v))
            return 0;
        sum += v[1];
    }
    return sum;
}

/* a read or write said EAGAIN: counted on its file, for edge-triggered
   epoll (fs/event.c: the program took all there was, or filled it up) */
static void note_eagain(uint64_t nr, uint64_t fd)
{
    int rd = nr == __NR_read || nr == __NR_readv || nr == __NR_recvfrom || nr == __NR_recvmsg ||
             nr == __NR_accept4
#ifdef __NR_accept
             || nr == __NR_accept
#endif
#ifdef __NR_recvmmsg
             || nr == __NR_recvmmsg
#endif
             ;
    int wr = nr == __NR_write || nr == __NR_writev || nr == __NR_sendto || nr == __NR_sendmsg
#ifdef __NR_sendmmsg
             || nr == __NR_sendmmsg
#endif
             ;
    if (!rd && !wr)
        return;
    struct file *f = fd_peek((int)fd);
    if (!f)
        return;
    if (rd)
        f->rblocked++;
    else
        f->wblocked++;
}

/* trace=NAME (or all): a failed call on the console; trace=+NAME every call */
static void trace_call(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, long r)
{
    if ((nr == __NR_write || nr == __NR_writev) && a0 == 2 && *trace_name == '+' && current &&
        strncmp(trace_name + 1, current->name, 15) == 0) {
        /* trace=+NAME: what it says on stderr (an assertion before abort) */
        uint64_t iov[2] = { a1, a2 };
        char text[161];
        if (nr == __NR_writev && copy_from_user(iov, a1, sizeof iov))
            iov[1] = 0;
        uint64_t k = iov[1] < 160 ? iov[1] : 160;
        if (k && copy_from_user(text, iov[0], k) == 0) {
            for (uint64_t i = 0; i < k; i++)
                if (text[i] < ' ' || text[i] > '~')
                    text[i] = '.';
            text[k] = 0;
            kprintf("trace: %d %s: stderr \"%s\"\n", current->pid, current->name, text);
        }
    }
    if (nr == __NR_sendmsg && *trace_name == '+' && current &&
        strncmp(trace_name + 1, current->name, 15) == 0) {
        /* trace=+NAME: what a sendmsg sends (its first piece: sd_notify's
           STATUS= and ERRNO= say why a service gives up) */
        uint64_t iov[2], hdr[7];
        char text[121];
        if (copy_from_user(hdr, a1, sizeof hdr) == 0 && hdr[3] &&
            copy_from_user(iov, hdr[2], sizeof iov) == 0) {
            uint64_t k = iov[1] < 120 ? iov[1] : 120;
            if (copy_from_user(text, iov[0], k) == 0) {
                for (uint64_t i = 0; i < k; i++)
                    if (text[i] < ' ' || text[i] > '~')
                        text[i] = '.';
                text[k] = 0;
                kprintf("trace: %d %s: sendmsg \"%s\"\n", current->pid, current->name, text);
            }
        }
    }
    if (trace_name && ((r < 0 && r > -4096) || *trace_name == '+' || nr == __NR_mount || nr == __NR_move_mount || nr == __NR_pivot_root ||
                       nr == __NR_umount2 || nr == __NR_unshare || nr == __NR_chroot || nr == __NR_fsopen ||
                       nr == __NR_fsconfig || nr == __NR_fsmount || nr == __NR_move_mount) && current &&
        (strcmp(trace_name + (*trace_name == '+'), "all") == 0 ||
         strncmp(trace_name + (*trace_name == '+'), current->name, 15) == 0))  /* (comm's 15) */
    {
        /* the path, for the calls that take one */
        uint64_t pa = 0;
        if (nr == __NR_open || nr == __NR_stat || nr == __NR_lstat || nr == __NR_access ||
            nr == __NR_execve || nr == __NR_chdir || nr == __NR_mkdir || nr == __NR_unlink ||
            nr == __NR_readlink || nr == __NR_chmod || nr == __NR_chown)
            pa = a0;
        else if (nr == __NR_openat || nr == __NR_newfstatat || nr == __NR_readlinkat ||
                 nr == __NR_fchmodat || nr == __NR_faccessat || nr == __NR_faccessat2 || nr == __NR_statx ||
                 nr == __NR_mount || nr == __NR_open_tree || nr == __NR_move_mount)
            pa = a1;
        else if (nr == __NR_umount2 || nr == __NR_chroot)
            pa = a0;
        uint64_t src = nr == __NR_mount && a0 ? user_string(a0, 256, 1) : 0;   /* (a bind's source) */
        if (src)
            kprintf("trace: %d %s: mount source \"%s\" flags %#llx\n", current->pid, current->name,
                    (const char *)(unsigned long)src, a3);
        else if (nr == __NR_mount)
            kprintf("trace: %d %s: mount flags %#llx\n", current->pid, current->name, a3);
        if (nr == __NR_fsconfig || nr == __NR_fsopen) {    /* (the key and value; fsopen's type) */
            uint64_t k = user_string(nr == __NR_fsopen ? a0 : a2, 256, 1);
            uint64_t v = nr == __NR_fsconfig && a1 == 1 && a3 ? user_string(a3, 256, 2) : 0;
            kprintf("trace: %d %s: %s \"%s\" \"%s\" = %ld\n", current->pid, current->name,
                    nr == __NR_fsopen ? "fsopen" : "fsconfig", k ? (const char *)(unsigned long)k : "",
                    v ? (const char *)(unsigned long)v : "", r);
        }
        if (pa && (pa = user_path(pa, 0))) {
            /* "/proc/self/fd/N" (systemd's way of naming a place): what N is */
            const char *ps = (const char *)(unsigned long)pa;
            char at[96] = "";
            if (memcmp(ps, "/proc/self/fd/", 14) == 0) {
                int fd = 0;
                for (const char *q = ps + 14; *q >= '0' && *q <= '9'; q++)
                    fd = fd * 10 + (*q - '0');
                struct file *tf2 = current->fdt && fd >= 0 && fd < current->fdt->max ? current->fdt->files[fd] : 0;
                if (tf2 && tf2->inode && fs_name(tf2->mnt, tf2->inode, at + 4, sizeof at - 4) == 0)
                    memcpy(at, " -> ", 4);
            }
            kprintf("trace: %d %s: syscall %llu \"%s\"%s (%#llx, %#llx, %#llx) = %ld\n", current->pid,
                    current->name, nr, ps, at, a0, a1, a2, r);
        }
        else
            kprintf("trace: %d %s: syscall %llu (%#llx, %#llx, %#llx) = %ld\n", current->pid,
                    current->name, nr, a0, a1, a2, r);
    }
}

static long syscall_dispatch1(struct trapframe *tf);

long syscall_dispatch(struct trapframe *tf)
{
    if (!kprof_on)
        return syscall_dispatch1(tf);
    /* its CPU time: all of it from here to the return is the kernel's */
    struct proc *me = current;
    uint64_t nr = tf_nr(tf), u0, s0, u1, s1;
    thread_times(me, &u0, &s0);
    long r = syscall_dispatch1(tf);
    thread_times(me, &u1, &s1);
    kprof_add(me, (int)nr, u1 + s1 - u0 - s0);
    return r;
}

/* 0192, step 2: calls that read only the caller's own state, run without
   the big lock (with one CPU it costs its xchg and user_return's walk;
   with eight, getpid waited three quarters of its time for the lock).
   Not when anything looks at calls (ptrace, seccomp, tracing, zerowatch;
   kprof still counts their time, with no lock wait), nor for NT processes or a 32-bit ABI's translated numbers.
   user_return takes the lock after all if it has work (a signal, a
   reschedule, ...). */
static int nolock_call(struct proc *me, struct trapframe *tf)
{
#ifdef USER_ILP32
    (void)me, (void)tf;
    return 0;
#else
    uint64_t nr = tf_nr(tf);
    if (zero_watch_on || trace_name || me->pt_flags || me->seccomp_mode || rulsw_on(me))
        return 0;
    if (FINE_LOCKS && nr == __NR_futex) {       /* a private wake, or wait without a timeout (CONFIG_BIGLOCK=n) */
        int op = (int)tf_arg(tf, 1), cmd = op & ~128;
        return (op & 128) && (cmd == 1 || cmd == 10 ||          /* FUTEX_PRIVATE_FLAG; FUTEX_WAKE, FUTEX_WAKE_BITSET */
                              ((cmd == 0 || cmd == 9) && !tf_arg(tf, 3)));      /* FUTEX_WAIT, FUTEX_WAIT_BITSET */
    }
    return nr == __NR_getpid || nr == __NR_gettid || nr == __NR_getuid || nr == __NR_geteuid ||
           nr == __NR_getgid || nr == __NR_getegid;
#endif
}

static long nolock_dispatch(struct proc *me, struct trapframe *tf)
{
    uint64_t nr = tf_nr(tf);
    if (nr == __NR_futex && (((int)tf_arg(tf, 1) & ~128) == 0 || ((int)tf_arg(tf, 1) & ~128) == 9))
        return futex_wait_nolock(tf_arg(tf, 0), (int)tf_arg(tf, 1), (uint32_t)tf_arg(tf, 2), (uint32_t)tf_arg(tf, 5));
    if (nr == __NR_futex) {
        long r = futex_wake_nolock(tf_arg(tf, 0), (int)tf_arg(tf, 1), (uint32_t)tf_arg(tf, 2),
                                   (uint32_t)tf_arg(tf, 5));
        if (r > 0)
            smp_kick();                 /* (an idle CPU for whom it woke) */
        return r;
    }
    switch (nr) {
    case __NR_getpid:  return pid_vnr(me->tgid);
    case __NR_gettid:  return pid_vnr(me->pid);
    case __NR_getuid:  return userns_show(0, me->uid);
    case __NR_getgid:  return userns_show(1, me->gid);
    case __NR_geteuid: return userns_show(0, me->euid);
    case __NR_getegid: return userns_show(1, me->egid);
    }
    return -ENOSYS;
}

/* the call is over: the places it walked to are no longer held for it */
static void walk_done(struct proc *me)
{
    me->nwalked = 0;
    if (me->walk_dead) {
        me->walk_dead = 0;
        fs_sweep();
    }
}

static long syscall_dispatch1(struct trapframe *tf)
{
    struct proc *me = current;
    acct_enter(me);                     /* (waiting for the lock is the kernel's time) */
    if (nolock_call(me, tf)) {
        me->orig_nr = tf_nr(tf);
        me->hr_tick = 0;
        long r = nolock_dispatch(me, tf);
        tf_set_ret(tf, (uint64_t)r);
        me->nolock = 1;
        return r;
    }
    uint64_t lock0 = kprof_on ? clock_ns() : 0;
    bkl_lock();                         /* released on the way out, in user_return */
    if (lock0) {
        kprof_add(me, 300000 + (int)tf_nr(tf), clock_ns() - lock0);
        kprof_hold(me, KPROF_HOLD_SYS + (int)tf_nr(tf));
    }
    if (zero_watch_on)
        zero_watch("entry", (long)tf_nr(tf));
    ticks_catch_up();
    me->orig_nr = tf_nr(tf);
    me->hr_tick = 0;                    /* (a fine timeout is this call's own) */
    long r;
    int traced = (me->pt_flags & (PT_SYSCALL | PT_STEP)) != 0;
    if (traced || me->seccomp_mode) {
        /* the tracer's stop first, then seccomp: either may skip the call,
           leaving its result in the frame */
        uint64_t nr = tf_nr(tf), a0 = tf_arg(tf, 0), a1 = tf_arg(tf, 1), a2 = tf_arg(tf, 2), a3 = tf_arg(tf, 3);
        int skip = traced && ptrace_syscall_enter(tf);
        if (!skip && me->seccomp_mode)
            skip = seccomp_enter(tf);
        r = skip ? (long)tf_ret(tf) : dispatch(tf);
        fd_release_held(me);
        walk_done(me);
        me->net_use = 0;
        kstack_check(me);
        ustack_check(me);
        if (r == -EAGAIN || (r >= 0 && (nr == __NR_write || nr == __NR_writev || nr == __NR_sendto ||
                                        nr == __NR_sendmsg) && (uint64_t)r < write_asked(nr, a1, a2)))
            note_eagain(nr, a0);
        if (trace_name)
            trace_call(nr, a0, a1, a2, a3, r);
        tf_set_ret(tf, (uint64_t)r);
        if (traced) {
            ptrace_syscall_exit(tf);
            r = (long)tf_ret(tf);
        }
        me->orig_nr = (uint64_t)-1;
        return r;
    }
    uint64_t nr = tf_nr(tf), a0 = tf_arg(tf, 0), a1 = tf_arg(tf, 1), a2 = tf_arg(tf, 2), a3 = tf_arg(tf, 3);
    r = dispatch(tf);
    fd_release_held(me);
    walk_done(me);
    me->net_use = 0;
    kstack_check(me);
    ustack_check(me);
    if (r == -EAGAIN || (r >= 0 && (nr == __NR_write || nr == __NR_writev || nr == __NR_sendto ||
                                    nr == __NR_sendmsg) && (uint64_t)r < write_asked(nr, a1, a2)))
        note_eagain(nr, a0);
    if (trace_name)
        trace_call(nr, a0, a1, a2, a3, r);
    return r;
}

/* preadv's offset: pos_lo, pos_hi (Linux's: on a 64-bit ABI pos_lo is all of it) */
static int64_t pos_lo_hi(uint64_t lo, uint64_t hi)
{
    return UWORD == 4 ? (int64_t)((uint32_t)lo | (hi << 32)) : (int64_t)lo;
}

static long dispatch_args(struct trapframe *tf, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                          uint64_t a3, uint64_t a4, uint64_t a5);

#ifdef USER_ILP32
/* A 32-bit program (asm/layout.h: USER_ILP32). Its time64 calls take the
   64-bit structures the kernel's own handlers already use; the calls with
   32-bit time and rlimit/tms are translated (ilp32_time, below); the
   structures not laid out for it here (the stat families without ARCH_STAT64) are refused
   (ENOSYS: a libc falls back) rather than written past its buffer. */
static const uint64_t ilp32_time64[][2] = {
    { __NR_clock_gettime64, __NR_clock_gettime },
    { __NR_clock_settime64, __NR_clock_settime },
    { __NR_clock_adjtime64, __NR_clock_adjtime },
    { __NR_clock_getres_time64, __NR_clock_getres },
    { __NR_clock_nanosleep_time64, __NR_clock_nanosleep },
    { __NR_timer_gettime64, __NR_timer_gettime },
    { __NR_timer_settime64, __NR_timer_settime },
    { __NR_timerfd_gettime64, __NR_timerfd_gettime },
    { __NR_timerfd_settime64, __NR_timerfd_settime },
    { __NR_utimensat_time64, __NR_utimensat },
    { __NR_pselect6_time64, __NR_pselect6 },
    { __NR_ppoll_time64, __NR_ppoll },
    { __NR_recvmmsg_time64, __NR_recvmmsg },
    { __NR_mq_timedsend_time64, __NR_mq_timedsend },
    { __NR_mq_timedreceive_time64, __NR_mq_timedreceive },
    { __NR_semtimedop_time64, __NR_semtimedop },
    { __NR_rt_sigtimedwait_time64, __NR_rt_sigtimedwait },
    { __NR_futex_time64, __NR_futex },
    { __NR_sched_rr_get_interval_time64, __NR_sched_rr_get_interval },
};

#define TIMEX_OLD (current->sys_nr != (long)__NR_clock_adjtime64)  /* struct timex of 32-bit longs (timex.c) */

static const uint64_t ilp32_refused[] = {
    ~0ULL,
#ifndef ARCH_STAT64
    __NR_stat,
    __NR_lstat,
    __NR_fstat,
    __NR_stat64,
    __NR_lstat64,
    __NR_fstat64,
    __NR_fstatat64,
#endif
};

/* the number the dispatcher takes, or -1: refused */
static long ilp32_nr(uint64_t nr)
{
    for (unsigned i = 0; i < sizeof ilp32_refused / sizeof ilp32_refused[0]; i++)
        if (nr == ilp32_refused[i])
            return -1;
    for (unsigned i = 0; i < sizeof ilp32_time64 / sizeof ilp32_time64[0]; i++)
        if (nr == ilp32_time64[i][0])
            return ilp32_time64[i][1];
    return (long)nr;
}

/* The calls with 32-bit time and the structures of longs, as Linux's
   compat layer has them: each such argument widened into a copy just
   below the program's stack pointer (its own memory: no user is running
   while the call is), the 64-bit handler run on the copy, and the result
   narrowed back into the program's structure. */
enum { T_TS = 1, T_TS2, T_ITS, T_TV, T_TV2, T_ITV, T_TMS, T_RLIM };
#ifndef ARCH_RLIM32_INFINITY
#define ARCH_RLIM32_INFINITY 0xFFFFFFFFu
#endif
enum { D_IN = 1, D_OUT = 2, D_INOUT = 3 };
static const struct { uint64_t nr; uint8_t arg, kind, dir, arg2, kind2, dir2; } ilp32_t32[] = {
    { __NR_clock_gettime,         1, T_TS,   D_OUT, 0, 0, 0 },
    { __NR_clock_getres,          1, T_TS,   D_OUT, 0, 0, 0 },
    { __NR_clock_settime,         1, T_TS,   D_IN, 0, 0, 0 },
    { __NR_nanosleep,             0, T_TS,   D_IN,    1, T_TS, D_OUT },
    { __NR_clock_nanosleep,       2, T_TS,   D_IN,    3, T_TS, D_OUT },
    { __NR_sched_rr_get_interval, 1, T_TS,   D_OUT, 0, 0, 0 },
    { __NR_utimensat,             2, T_TS2,  D_IN, 0, 0, 0 },
    { __NR_ppoll,                 2, T_TS,   D_INOUT, 0, 0, 0 },
    { __NR_pselect6,              4, T_TS,   D_INOUT, 0, 0, 0 },
    { __NR_rt_sigtimedwait,       2, T_TS,   D_IN, 0, 0, 0 },
    { __NR_recvmmsg,              4, T_TS,   D_IN, 0, 0, 0 },
    { __NR_mq_timedsend,          4, T_TS,   D_IN, 0, 0, 0 },
    { __NR_mq_timedreceive,       4, T_TS,   D_IN, 0, 0, 0 },
    { __NR_semtimedop,            3, T_TS,   D_IN, 0, 0, 0 },
    { __NR_futex,                 3, T_TS,   D_IN, 0, 0, 0 },     /* (only the ops with a timeout) */
    { __NR_timer_settime,         2, T_ITS,  D_IN,    3, T_ITS, D_OUT },
    { __NR_timer_gettime,         1, T_ITS,  D_OUT, 0, 0, 0 },
    { __NR_timerfd_settime,       2, T_ITS,  D_IN,    3, T_ITS, D_OUT },
    { __NR_timerfd_gettime,       1, T_ITS,  D_OUT, 0, 0, 0 },
    { __NR_gettimeofday,          0, T_TV,   D_OUT, 0, 0, 0 },
    { __NR_settimeofday,          0, T_TV,   D_IN, 0, 0, 0 },
    { __NR_select,                4, T_TV,   D_INOUT, 0, 0, 0 },
    { __NR_utimes,                1, T_TV2,  D_IN, 0, 0, 0 },
    { __NR_futimesat,             2, T_TV2,  D_IN, 0, 0, 0 },
    { __NR_utime,                 1, T_TS,   D_IN, 0, 0, 0 },     /* (two times: both signed) */
    { __NR_getitimer,             1, T_ITV,  D_OUT, 0, 0, 0 },
    { __NR_setitimer,             1, T_ITV,  D_IN,    2, T_ITV, D_OUT },
    { __NR_times,                 0, T_TMS,  D_OUT, 0, 0, 0 },
    { __NR_getrlimit,             1, T_RLIM, D_OUT, 0, 0, 0 },
    { __NR_setrlimit,             1, T_RLIM, D_IN, 0, 0, 0 },
};

/* the program's words in one structure of kind k, and the kernel's (all 64-bit) */
static unsigned t32_words(int k)
{
    return k == T_TS || k == T_TV || k == T_RLIM ? 2 : 4;
}

static int64_t t32_widen(int k, uint32_t w)
{
    if (k == T_RLIM)                    /* RLIM_INFINITY is ~0 in both (MIPS: the largest long) */
        return w == ARCH_RLIM32_INFINITY ? -1 : (int64_t)w;
    if (k == T_TMS)
        return (int64_t)w;              /* (clock_t counts up) */
    return (int64_t)(int32_t)w;         /* time_t, long nsec/usec: signed */
}

static uint32_t t32_narrow(int k, int64_t v)
{
    if (k == T_RLIM)
        return (uint64_t)v > ARCH_RLIM32_INFINITY ? ARCH_RLIM32_INFINITY : (uint32_t)v;
    return (uint32_t)v;                 /* (32-bit time: Linux's compat truncates too) */
}

/* wide: the same call with 64-bit time. Its structures are the kernel's own,
   but for tv_nsec, a long: the four bytes after it are padding, whatever
   is in them (Linux's get_timespec64 drops them too), so a structure with
   something there is copied as well, less that. */
static long ilp32_time(struct trapframe *tf, uint64_t nr, int wide)
{
    unsigned e;
    for (e = 0; e < sizeof ilp32_t32 / sizeof ilp32_t32[0] && ilp32_t32[e].nr != nr; e++)
        ;
    if (e == sizeof ilp32_t32 / sizeof ilp32_t32[0])
        return -ENOSYS;
    uint64_t a[6];
    for (int i = 0; i < 6; i++)
        a[i] = tf_arg(tf, i);
    if (nr == __NR_futex) {
        int op = (int)a[1] & 127;       /* (less FUTEX_PRIVATE_FLAG, FUTEX_CLOCK_REALTIME) */
        if (op != 0 && op != 6 && op != 9 && op != 11 && op != 13)   /* WAIT, LOCK_PI, WAIT_BITSET, WAIT_REQUEUE_PI, LOCK_PI2 */
            return wide ? -ENOSYS : dispatch_args(tf, nr, a[0], a[1], a[2], a[3], a[4], a[5]);   /* (a3 is a value) */
    }
    uint64_t sp = tf_sp(tf) & ~(uint64_t)15;
    struct { int arg, kind, dir; uint64_t user, shadow; } p[2] = {
        { ilp32_t32[e].arg, ilp32_t32[e].kind, ilp32_t32[e].dir, 0, 0 },
        { ilp32_t32[e].arg2, ilp32_t32[e].kind2, ilp32_t32[e].dir2, 0, 0 },
    };
    int shadows = 0;
    uint64_t below = 128;               /* (past the window ABI's save area) */
    for (int j = 0; j < 2 && p[j].kind; j++) {
        p[j].user = a[p[j].arg] & 0xFFFFFFFFu;
        if (!p[j].user)
            continue;                   /* NULL stays NULL */
        unsigned n = t32_words(p[j].kind);
        uint32_t w[4];
        int64_t v[4];
        if (wide) {
            int pad = 0;
            if (!(p[j].dir & D_IN)) {
                p[j].user = 0;          /* (written by the handler itself) */
                continue;
            }
            if (copy_from_user(v, p[j].user, 8 * n) < 0)
                return -EFAULT;
            for (unsigned i = 1; i < n; i += 2)
                pad |= v[i] != (int32_t)v[i], v[i] = (int32_t)v[i];
            if (!pad) {
                p[j].user = 0;
                continue;
            }
        } else {
            if (copy_from_user(w, p[j].user, 4 * n) < 0)
                return -EFAULT;         /* (an output too: the copy back would fail) */
            for (unsigned i = 0; i < n; i++)
                v[i] = t32_widen(p[j].kind, w[i]);
        }
        shadows++;
        below += 8 * n;
        p[j].shadow = sp - below;
        if (copy_to_user(p[j].shadow, v, 8 * n) < 0)
            return -EFAULT;             /* (no room below the stack pointer) */
        a[p[j].arg] = p[j].shadow;
    }
    if (wide && !shadows)
        return -ENOSYS;                 /* (as it is: the caller's way) */
    long r = dispatch_args(tf, nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    for (int j = 0; j < 2 && p[j].kind; j++) {
        if (!p[j].user || !(p[j].dir & D_OUT))
            continue;
        unsigned n = t32_words(p[j].kind);
        uint32_t w[4];
        int64_t v[4];
        if (copy_from_user(v, p[j].shadow, 8 * n) < 0)
            return -EFAULT;
        if (wide) {
            if (copy_to_user(p[j].user, v, 8 * n) < 0)
                return -EFAULT;
            continue;
        }
        for (unsigned i = 0; i < n; i++)
            w[i] = t32_narrow(p[j].kind, v[i]);
        if (copy_to_user(p[j].user, w, 4 * n) < 0)
            return -EFAULT;
    }
    return r;
}
#else
#define TIMEX_OLD 0
#endif

static long dispatch(struct trapframe *tf)
{
    uint64_t a0 = tf_arg(tf, 0), a1 = tf_arg(tf, 1), a2 = tf_arg(tf, 2);
    uint64_t a3 = tf_arg(tf, 3), a4 = tf_arg(tf, 4), a5 = tf_arg(tf, 5);
    if (rulsw_on(current))
        return rulsw_syscall(tf);       /* an NT process: NOT serves it (rulsw.c; 0 without CONFIG_RULSW) */
    uint64_t nr = tf_nr(tf);
    current->sys_nr = (long)nr;
    current->no_restart = 0;
#ifdef USER_ILP32
#ifdef ARCH_NR_INNER                    /* (asm/unistd.h: numbers for what only the kernel names) */
    if (nr >= ARCH_NR_INNER)
        return -ENOSYS;
#endif
    long t = ilp32_time(tf, nr, 0);
    if (t != -ENOSYS)
        return t;
    long n32 = ilp32_nr(nr);
    if (n32 < 0)
        return -ENOSYS;
    if ((uint64_t)n32 != nr && (t = ilp32_time(tf, (uint64_t)n32, 1)) != -ENOSYS)
        return t;
    nr = (uint64_t)n32;
    if (nr == __NR_lseek || nr == __NR_truncate || nr == __NR_ftruncate)
        a1 = (uint64_t)arg_long(a1);    /* off_t: signed, 32 bits */
    /* loff_t in a register pair: the low word in the next even argument,
       then the high (Linux/Xtensa's C convention; measured with
       qemu-xtensa -strace, 2026-11-26). Each onto its 64-bit call; one
       this ABI has no number for (it is past SYS_NR_BOUND): its handler. */
#if CPU_BIG_ENDIAN                       /* (the high word first) */
#define PAIR(hi, lo) ((uint32_t)(lo) | (uint64_t)(hi) << 32)
#else
#define PAIR(lo, hi) ((uint32_t)(lo) | (uint64_t)(hi) << 32)
#endif
#ifdef ARCH_PAIRS_PACKED                /* (i386: in the next two, even or odd) */
    switch (nr) {
    case __NR_pread64: case __NR_pwrite64:          /* fd, buf, count, pos */
        a3 = PAIR(a3, a4);
        break;
    case __NR_truncate64:                           /* path, len */
        nr = __NR_truncate, a1 = PAIR(a1, a2);
        break;
    case __NR_ftruncate64:
        nr = __NR_ftruncate, a1 = PAIR(a1, a2);
        break;
    case __NR_fallocate:                            /* fd, mode, off, len */
        a2 = PAIR(a2, a3), a3 = PAIR(a4, a5);
        break;
    case __NR_fadvise64_64:                         /* fd, off, len, advice */
        return sys_advise((long)a0, (int64_t)PAIR(a1, a2), (int64_t)PAIR(a3, a4), (int)a5);
    case __NR_fadvise64:                            /* fd, off, a 32-bit len, advice */
        return sys_advise((long)a0, (int64_t)PAIR(a1, a2), arg_long(a3), (int)a4);
    case __NR_readahead:                            /* fd, off, count */
        a1 = PAIR(a1, a2), a2 = a3;
        break;
    case __NR_sync_file_range:                      /* fd, off, nbytes, flags */
        return sys_sync_file_range((long)a0, (int64_t)PAIR(a1, a2), (int64_t)PAIR(a3, a4), (unsigned)a5);
    }
#else
    switch (nr) {
    case __NR_pread64: case __NR_pwrite64:          /* fd, buf, count, -, pos */
        a3 = PAIR(a4, a5);
        break;
    case __NR_truncate64:                           /* path, -, len */
        nr = __NR_truncate, a1 = PAIR(a2, a3);
        break;
    case __NR_ftruncate64:
        nr = __NR_ftruncate, a1 = PAIR(a2, a3);
        break;
    case __NR_fallocate:                            /* fd, mode, off, len */
        a2 = PAIR(a2, a3), a3 = PAIR(a4, a5);
        break;
#ifdef ARCH_PAIRS_7                     /* (seven arguments: MIPS) */
    case __NR_fadvise64_64:                         /* fd, -, off, len, advice */
        return sys_advise((long)a0, (int64_t)PAIR(a2, a3), (int64_t)PAIR(a4, a5), (int)tf_arg(tf, 6));
    case __NR_sync_file_range:                      /* fd, -, off, nbytes, flags */
        return sys_sync_file_range((long)a0, (int64_t)PAIR(a2, a3), (int64_t)PAIR(a4, a5), (unsigned)tf_arg(tf, 6));
#else
    case __NR_fadvise64_64:                         /* fd, advice, off, len */
        return sys_advise((long)a0, (int64_t)PAIR(a2, a3), (int64_t)PAIR(a4, a5), (int)a1);
#endif
    case __NR_readahead:                            /* fd, -, off, count */
        a1 = PAIR(a2, a3), a2 = a4;
        break;
    case __NR_sync_file_range2:                     /* fd, flags, off, nbytes */
        return sys_sync_file_range((long)a0, (int64_t)PAIR(a2, a3), (int64_t)PAIR(a4, a5), (unsigned)a1);
    }
#endif
#undef PAIR
#endif
    return dispatch_args(tf, nr, a0, a1, a2, a3, a4, a5);
}

/* the arch's own calls by number and arguments, not the trapframe's: a
   call made for another (rulsw.c's forward: NOT's delegated
   set_thread_area for a new 32-bit thread) is not the one in tf (0202).
   An arch without its own: arch_dispatch(tf), when the call is tf's */
__attribute__((weak)) long arch_dispatch_args(struct trapframe *tf, uint64_t nr, const uint64_t a[6])
{
    (void)a;
    return nr == tf_nr(tf) ? arch_dispatch(tf) : -ENOSYS;
}

long syscall_run(struct trapframe *tf, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                 uint64_t a3, uint64_t a4, uint64_t a5)
{
    return dispatch_args(tf, nr, a0, a1, a2, a3, a4, a5);
}

/* every arch's syscall numbers (and so the switch's jump table) are below
   it: a larger one is no call */
#ifdef ARCH_NR_BOUND                    /* (MIPS's begin at 4000) */
#define SYS_NR_BOUND ARCH_NR_BOUND
#else
#define SYS_NR_BOUND 1024
#endif

static long dispatch_args(struct trapframe *tf, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                          uint64_t a3, uint64_t a4, uint64_t a5)
{
    /* Spectre v1 (0163): the switch's table read with a number masked to
       its range, so a call number past it reads no kernel memory while the
       CPU speculates past the range check */
    const uint64_t asked = nr;          /* (an arch's own calls may be past the table: ARM's set_tls) */
    nr = nr < SYS_NR_BOUND ? array_index_nospec(nr, SYS_NR_BOUND) : SYS_NR_BOUND;
    switch (nr) {
    case __NR_socket:             return sys_socket((int)a0, (int)a1, (int)a2);
    case __NR_connect:            return sys_connect((long)a0, a1, a2);
#ifdef __NR_accept
    case __NR_accept:             return sys_accept4((long)a0, a1, a2, 0);
#endif
    case __NR_accept4:            return sys_accept4((long)a0, a1, a2, (int)a3);
    case __NR_sendto:             return sys_sendto((long)a0, a1, a2, (int)a3, a4, a5);
    case __NR_recvfrom:           return sys_recvfrom((long)a0, a1, a2, (int)a3, a4, a5);
    case __NR_sendmsg:            return sys_msg((long)a0, a1, (int)a2, 0);
    case __NR_recvmsg:            return sys_msg((long)a0, a1, (int)a2, 1);
    case __NR_shutdown:           return sys_shutdown((long)a0, (int)a1);
    case __NR_bind:               return sys_bind((long)a0, a1, a2);
    case __NR_listen:             return sys_listen((long)a0, (int)a1);
    case __NR_getsockname:        return sys_getname((long)a0, a1, a2, 0);
    case __NR_getpeername:        return sys_getname((long)a0, a1, a2, 1);
    case __NR_socketpair:         return sys_socketpair((int)a0, (int)a1, (int)a2, a3);
    case __NR_setsockopt:         return sys_setsockopt((long)a0, (int)a1, (int)a2, a3, a4);
    case __NR_getsockopt:         return sys_getsockopt((long)a0, (int)a1, (int)a2, a3, a4);
    case __NR_fork:
    case __NR_vfork:              return proc_fork(SIGCHLD, 0, 0, 0, 0, 0);   /* (as Linux's: a tracer
                                     sees PTRACE_EVENT_FORK, not CLONE; vfork as a fork here) */
    case __NR_clone:              /* CLONE_PIDFD's descriptor goes where the parent's tid would */
#ifdef ARCH_S390_ABI                    /* (the stack comes first) */
        nr = a0, a0 = a1, a1 = nr;
#endif
        if ((a0 & 0x1000) && (a0 & 0x00100000))
            return -EINVAL;
#ifdef CLONE_BACKWARDS
        return proc_fork(a0, a1, a2, a4, a3, a2);      /* (flags, stack, ptid, tls, ctid) */
#else
        return proc_fork(a0, a1, a2, a3, a4, a2);
#endif
    case __NR_clone3:             return sys_clone3(a0, a1);
    case __NR_unshare:            return proc_unshare(a0);
    case __NR_setns:              return sys_setns((long)a0, (uint32_t)a1);
    case __NR_execveat:           return sys_execveat((long)(int)a0, a1, a2, a3, (int)a4);
    case __NR_pidfd_open:         return sys_pidfd_open((int)a0, (unsigned)a1);
    case __NR_open_tree:          return sys_open_tree((long)(int)a0, a1, (unsigned)a2);
    case __NR_statmount:          return sys_statmount(a0, a1, a2, (unsigned)a3);
    case __NR_listmount:          return sys_listmount(a0, a1, a2, (unsigned)a3);
    case __NR_move_mount:         return sys_move_mount((long)(int)a0, a1, (long)(int)a2, a3, (unsigned)a4);
    case __NR_fsopen:             return sys_fsopen(a0, (unsigned)a1);
    case __NR_fsconfig:           return sys_fsconfig((long)(int)a0, (unsigned)a1, a2, a3, (int)a4);
    case __NR_fsmount:            return sys_fsmount((long)(int)a0, (unsigned)a1, (unsigned)a2);
    case __NR_fspick:             return sys_fspick((long)(int)a0, a1, (unsigned)a2);
    case __NR_mount_setattr:      return sys_mount_setattr((long)(int)a0, a1, (unsigned)a2, a3, a4);
    case __NR_pidfd_send_signal:  return sys_pidfd_send_signal((int)a0, (int)a1, a2, (unsigned)a3);
    case __NR_pidfd_getfd:        return sys_pidfd_getfd((int)a0, (int)a1, (unsigned)a2);
    case __NR_execve:             return sys_execve(a0, a1, a2);
    case __NR_wait4:              return proc_wait4((int)a0, a1, (int)a2, a3);
    case __NR_waitid:             return proc_waitid((int)a0, (int)a1, a2, (int)a3, a4);
    case __NR_kill:               return sys_kill((int)a0, (int)a1);
    case __NR_tkill:              return (int)a0 <= 0 ? -EINVAL : sys_tkill(-1, (int)a0, (int)a1);
    case __NR_tgkill:             return (int)a0 <= 0 || (int)a1 <= 0 ? -EINVAL : sys_tkill((int)a0, (int)a1, (int)a2);
    case __NR_rt_sigqueueinfo:    return sys_sigqueueinfo((int)a0, 0, (int)a1, a2);
    case __NR_rt_tgsigqueueinfo:  return sys_sigqueueinfo((int)a0, (int)a1, (int)a2, a3);
    case __NR_rt_sigaction:       return sys_rt_sigaction((int)a0, a1, a2, a3);
    case __NR_rt_sigprocmask:     return sys_rt_sigprocmask((int)a0, a1, a2, a3);
    case __NR_rt_sigreturn:       return sys_rt_sigreturn(tf);
    case __NR_rt_sigsuspend:      return sys_rt_sigsuspend(a0, a1);
    case __NR_rt_sigtimedwait:    return sys_rt_sigtimedwait(a0, a1, a2, a3);
    case __NR_rt_sigpending:      return sys_rt_sigpending(a0, a1);
    case __NR_pause:              return sys_pause();
    case __NR_sched_yield:        yield(); return 0;
    case __NR_sched_setparam:     return sys_sched_set((int)a0, -1, a1);
    case __NR_sched_getparam:     return sys_sched_getparam((int)a0, a1);
    case __NR_sched_setscheduler: return sys_sched_set((int)a0, (int)a1, a2);
    case __NR_sched_getscheduler: return sys_sched_getscheduler((int)a0);
    case __NR_sched_get_priority_max:
        return policy_ok((int)a0) ? (rt_policy((int)a0) ? 99 : 0) : -EINVAL;
    case __NR_sched_get_priority_min:
        return policy_ok((int)a0) ? (rt_policy((int)a0) ? 1 : 0) : -EINVAL;
    case __NR_sched_rr_get_interval: return sys_sched_rr_get_interval((int)a0, a1);
    case __NR_sched_setaffinity:  return sys_sched_setaffinity((int)a0, a1, a2);
    case __NR_sched_setattr:      return sys_sched_setattr((int)a0, a1, (unsigned)a2);
    case __NR_sched_getattr:      return sys_sched_getattr((int)a0, a1, (unsigned)a2, (unsigned)a3);
    case __NR_personality:        {
        struct proc *l = proc_leader(current);
        uint32_t old = l->personality;
        if ((uint32_t)a0 != 0xFFFFFFFFu)
            l->personality = (uint32_t)a0;
        return old;
    }
    case __NR_mlock:              return sys_mlock(a0, a1, 0, 1);
    case __NR_mlock2:             return sys_mlock(a0, a1, (unsigned)a2, 1);
    case __NR_munlock:            return sys_mlock(a0, a1, 0, 0);
    case __NR_mlockall:           return sys_mlockall((int)a0);
    case __NR_munlockall:         return sys_munlockall();
    case __NR_swapon: {
        uint64_t path = user_path(a0, 0);
        return path ? swap_on((const char *)(unsigned long)path, (int)a1) : -EFAULT;
    }
    case __NR_swapoff: {
        uint64_t path = user_path(a0, 0);
        return path ? swap_off((const char *)(unsigned long)path) : -EFAULT;
    }
    case __NR_getcpu:             {     /* getcpu: this CPU, node 0 */
        uint32_t cpu = (uint32_t)cpu_index(), node = 0;
        if ((a0 && put_user(cpu, a0)) || (a1 && put_user(node, a1)))
            return -EFAULT;
        return 0;
    }
    case __NR_membarrier:         return sys_membarrier((int)a0, (unsigned)a1);
    case __NR_splice:             return sys_splice((long)(int)a0, a1, (long)(int)a2, a3, a4, (unsigned)a5);
    case __NR_tee:                return sys_tee((long)(int)a0, (long)(int)a1, a2, (unsigned)a3);
    case __NR_vmsplice:           return sys_vmsplice((long)(int)a0, a1, a2, (unsigned)a3);
    case __NR_preadv:             return pos_lo_hi(a3, a4) < 0 ? -EINVAL : sys_prwv((long)a0, a1, (long)a2, pos_lo_hi(a3, a4), 0, 0);
    case __NR_pwritev:            return pos_lo_hi(a3, a4) < 0 ? -EINVAL : sys_prwv((long)a0, a1, (long)a2, pos_lo_hi(a3, a4), 0, 1);
    case __NR_preadv2:            return sys_prwv((long)a0, a1, (long)a2, pos_lo_hi(a3, a4), (int)a5, 0);
    case __NR_pwritev2:           return sys_prwv((long)a0, a1, (long)a2, pos_lo_hi(a3, a4), (int)a5, 1);
    case __NR_copy_file_range:    return sys_copy_file_range((long)a0, a1, (long)a2, a3, a4, (unsigned)a5);
    case __NR_fallocate:          return sys_fallocate((long)a0, (int)a1, (int64_t)a2, (int64_t)a3);
    case __NR_setxattr: case __NR_lsetxattr:
        return do_setxattr(AT_FDCWD, a0, nr == __NR_lsetxattr ? AT_SYMLINK_NOFOLLOW : 0, a1, a2, a3, (int)a4);
    case __NR_fsetxattr:          return do_setxattr((long)(int)a0, 0, 0, a1, a2, a3, (int)a4);
    case __NR_getxattr: case __NR_lgetxattr:
        return do_getxattr(AT_FDCWD, a0, nr == __NR_lgetxattr ? AT_SYMLINK_NOFOLLOW : 0, a1, a2, a3);
    case __NR_fgetxattr:          return do_getxattr((long)(int)a0, 0, 0, a1, a2, a3);
    case __NR_listxattr: case __NR_llistxattr:
        return do_listxattr(AT_FDCWD, a0, nr == __NR_llistxattr ? AT_SYMLINK_NOFOLLOW : 0, a1, a2);
    case __NR_flistxattr:         return do_listxattr((long)(int)a0, 0, 0, a1, a2);
    case __NR_removexattr: case __NR_lremovexattr:
        return do_removexattr(AT_FDCWD, a0, nr == __NR_lremovexattr ? AT_SYMLINK_NOFOLLOW : 0, a1);
    case __NR_fremovexattr:       return do_removexattr((long)(int)a0, 0, 0, a1);
    case __NR_setxattrat: case __NR_getxattrat: case __NR_listxattrat: case __NR_removexattrat:
        return xattr_at(nr, (long)(int)a0, a1, (unsigned)a2, a3, a4, a5);
    case __NR_setpgid:            return sys_setpgid((long)a0, (long)a1);
    case __NR_getpgid:            return sys_getpgid((long)a0);
    case __NR_getpgrp:            return pid_vnr(current->pgid);
    case __NR_setsid:             return sys_setsid();
    case __NR_getsid:             return sys_getsid((long)a0);
    case __NR_pipe:               return sys_pipe2(a0, 0);
    case __NR_pipe2:              return sys_pipe2(a0, (int)a1);
    case __NR_dup3:               return sys_dup3((long)a0, (long)a1, (int)a2);
    case __NR_poll:               return sys_poll(a0, a1, (int)a2);
    case __NR_ppoll:              return sys_ppoll(a0, a1, a2, a3, a4);
    case __NR_epoll_create:
        return (int)a0 <= 0 ? -EINVAL : sys_epoll_create1(0);     /* (an int: -1 is 0xffffffff in a0) */
    case __NR_epoll_create1:      return sys_epoll_create1((int)a0);
    case __NR_epoll_ctl:          return sys_epoll_ctl_u((int)a0, (int)a1, (int)a2, a3);
    case __NR_epoll_wait:         return sys_epoll_pwait((int)a0, a1, (int)a2, ms_ticks((int)a3), 0, 0);
    case __NR_epoll_pwait:        return sys_epoll_pwait((int)a0, a1, (int)a2, ms_ticks((int)a3), a4, a5);
    case __NR_epoll_pwait2:       {     /* epoll_pwait2: a timespec */
        int64_t ts[2];
        if (a3 && copy_from_user(ts, a3, sizeof ts))
            return -EFAULT;
        if (a3 && UWORD == 4)           /* (its nsec is a long; what follows it is padding) */
            ts[1] = (int32_t)ts[1];
        if (a3 && (ts[0] < 0 || ts[1] < 0 || ts[1] >= 1000000000))
            return -EINVAL;
        return sys_epoll_pwait((int)a0, a1, (int)a2, timespec_ticks(a3 ? ts : 0), a4, a5);
    }
    case __NR_memfd_create:       return sys_memfd_create(a0, (unsigned)a1);
    case __NR_eventfd:            return sys_eventfd2(a0, 0);
    case __NR_eventfd2:           return sys_eventfd2(a0, (int)a1);
    case __NR_timerfd_create:     return sys_timerfd_create((int)a0, (int)a1);
    case __NR_timerfd_settime:    return sys_timerfd_settime_u((int)a0, (int)a1, a2, a3);
    case __NR_timerfd_gettime:    return sys_timerfd_gettime_u((int)a0, a1);
    case __NR_signalfd:           return sys_signalfd_u((int)a0, a1, a2, 0);
    case __NR_signalfd4:          return sys_signalfd_u((int)a0, a1, a2, (int)a3);
    case __NR_select:             return sys_select((long)a0, a1, a2, a3, a4);
    case __NR_pselect6:           return sys_pselect6((long)a0, a1, a2, a3, a4, a5);
    case __NR_nanosleep:          return sys_nanosleep(a0, a1);
    case __NR_clock_nanosleep:    return sys_clock_nanosleep((int)a0, (int)a1, a2, a3);
    case __NR_gettimeofday:       return sys_gettimeofday(a0, a1);
    case __NR_settimeofday:       return sys_settimeofday(a0);
    case __NR_clock_settime:      return sys_clock_settime((int)a0, a1);
    case __NR_clock_getres:       {
        struct timespec_k ts;
        struct proc *who;
        int thread;
        if (now((int)a0, &ts) < 0)
            return -EINVAL;
        if (a1) {
            int fine = clock_fine() && a0 != CLOCK_REALTIME_COARSE && a0 != CLOCK_MONOTONIC_COARSE &&
                       !cpu_clock_of((int)a0, &who, &thread);
            int64_t res[2] = { 0, fine ? 1 : 1000000000 / HZ };
            return copy_to_user(a1, res, sizeof res);   /* (a bad one: EFAULT, as Linux) */
        }
        return 0;
    }
    case __NR_times:              return sys_times(a0);
    case __NR_sysinfo:            return sys_sysinfo(a0);
    case __NR_getrusage:          return sys_getrusage((int)a0, a1);
    case __NR_rename:             return sys_renameat(AT_FDCWD, a0, AT_FDCWD, a1);
    case __NR_renameat:           return sys_renameat((long)(int)a0, a1, (long)(int)a2, a3);
    case __NR_renameat2:          return sys_renameat2((long)(int)a0, a1, (long)(int)a2, a3, (unsigned)a4);
    case __NR_rmdir:              return sys_unlinkat(AT_FDCWD, a0, AT_REMOVEDIR);
    case __NR_link:               return sys_linkat(AT_FDCWD, a0, AT_FDCWD, a1, 0);
    case __NR_linkat:             return sys_linkat((long)(int)a0, a1, (long)(int)a2, a3, (int)a4);
    case __NR_symlink:            return sys_symlinkat(a0, AT_FDCWD, a1);
    case __NR_symlinkat:          return sys_symlinkat(a0, (long)(int)a1, a2);
    case __NR_readlink:           return sys_readlinkat(AT_FDCWD, a0, a1, a2);
    case __NR_readlinkat:         return sys_readlinkat((long)(int)a0, a1, a2, a3);
    case __NR_mknod:              return sys_mknodat(AT_FDCWD, a0, (uint32_t)a1, a2);
    case __NR_mknodat:            return sys_mknodat((long)(int)a0, a1, (uint32_t)a2, a3);
    case __NR_fchmodat:           return sys_fchmodat((long)(int)a0, a1, (uint32_t)a2);
    case __NR_sendfile:           return sys_sendfile((long)a0, (long)a1, a2, a3, 0);
#ifdef __NR_sendfile32
    case __NR_sendfile32:         return sys_sendfile((long)a0, (long)a1, a2, a3, 1);
#endif
    case __NR_reboot:
        if (!capable(CAP_SYS_BOOT))
            return -EPERM;
        if ((uint32_t)a0 != 0xfee1dead)
            return -EINVAL;
        if ((uint32_t)a2 == 0 || (uint32_t)a2 == 0x89abcdef)   /* CAD on/off */
            return 0;
        if ((uint32_t)a2 == 0x01234567 || (uint32_t)a2 == 0xa1b2c3d4) {   /* restart (with a word to the firmware: not passed on) */
            kprintf("rainyday: restart\n");
            kernel_restart();
        }
        if ((uint32_t)a2 != 0x4321fedc && (uint32_t)a2 != 0xcdef0123)
            return -EINVAL;             /* (it halted the machine) */
        kprintf("rainyday: %s\n", (uint32_t)a2 == 0x4321fedc ? "power off" : "halt");
        kernel_shutdown(0);
    case __NR_statx:              return sys_statx((long)(int)a0, a1, (int)a2, (uint32_t)a3, a4);
    case __NR_name_to_handle_at:  return sys_name_to_handle_at((long)(int)a0, a1, a2, a3, (int)a4);
    case __NR_open_by_handle_at:  return sys_open_by_handle_at((long)(int)a0, a1, (int)a2);
    case __NR_faccessat2:         return sys_faccessat((long)(int)a0, a1, (int)a2, (int)a3);
    case __NR_truncate:           return sys_truncate(a0, (int64_t)a1);
    case __NR_utimensat:          return sys_utimensat((long)(int)a0, a1, a2, (int)a3);
    case __NR_utimes:             return a0 ? sys_futimesat(AT_FDCWD, a0, a1) : -EFAULT;
    case __NR_futimesat:          return sys_futimesat((long)(int)a0, a1, a2);
#ifdef ARCH_STAT64
    case __NR_stat64:             return sys_fstatat(AT_FDCWD, a0, a1, 0);
    case __NR_lstat64:            return sys_fstatat(AT_FDCWD, a0, a1, AT_SYMLINK_NOFOLLOW);
    case __NR_fstat64:            return sys_fstat((long)a0, a1);
    case __NR_fstatat64:          return sys_fstatat((long)(int)a0, a1, a2, (int)a3);
#endif
#ifdef __NR_statfs64                    /* (powerpc's libcs, 32-bit programs: the size between) */
    case __NR_statfs64:
#endif
    case __NR_statfs: {
        if (nr != __NR_statfs) {
            if (!STATFS64_OK(a1))
                return -EINVAL;
            a1 = a2;
        }
        struct path p;
        if (!(a0 = user_path(a0, 0)))
            return upath_err();
        int r = fs_lookup_path(current->cwd, (const char *)(unsigned long)a0, &p);
        if (r < 0)
            return r;
        return sys_statfs(p, a1, nr == __NR_statfs);
    }
#ifdef __NR_fstatfs64                    /* (powerpc's libcs, 32-bit programs: the size between) */
    case __NR_fstatfs64:
#endif
    case __NR_fstatfs: {
        if (nr != __NR_fstatfs) {
            if (!STATFS64_OK(a1))
                return -EINVAL;
            a1 = a2;
        }
        struct file *f = fd_get_raw((long)a0);
        if (!f)
            return -EBADF;
        return sys_statfs((struct path){ f->mnt, f->inode }, a1, nr == __NR_fstatfs);
    }
    case __NR_chroot:             return sys_chroot(a0);
    case __NR_mount:              return sys_mount(a0, a1, a2, a3, a4);
    case __NR_umount2:            return sys_umount(a0, (int)a1);
    case __NR_sync:               sys_sync(); return 0;         /* (no argument: whatever a0 holds is not an fd) */
    case __NR_syncfs:             return fd_get((long)a0) ? sys_sync() : -EBADF;
    case __NR_fsync:              return sys_fsync((long)a0, 0);
    case __NR_fdatasync:          return sys_fsync((long)a0, 1);
    case __NR_chown:              return sys_fchownat(AT_FDCWD, a0, (uint32_t)a1, (uint32_t)a2, 0, -1);
    case __NR_lchown:             return sys_fchownat(AT_FDCWD, a0, (uint32_t)a1, (uint32_t)a2, AT_SYMLINK_NOFOLLOW, -1);
    case __NR_fchown:             return sys_fchownat(AT_FDCWD, 0, (uint32_t)a1, (uint32_t)a2, 0, (long)a0);
    case __NR_fchownat:           return sys_fchownat((long)(int)a0, a1, (uint32_t)a2, (uint32_t)a3, (int)a4, -1);
    case __NR_flock:              {
        struct file *f = fd_get((long)(int)a0);
        return f ? lock_flock(f, (int)a1) : -EBADF;
    }
    case __NR_madvise:            return sys_madvise(a0, a1, (int)a2);
    case __NR_process_madvise:    return sys_process_madvise((int)a0, a1, a2, (int)a3, (unsigned)a4);
    case __NR_process_mrelease:   return sys_process_mrelease((int)a0, (unsigned)a1);
    case __NR_mseal:              return sys_mseal(a0, a1, a2);
    case __NR_mbind:              return sys_mbind(a0, a1, (int)a2, a3, a4, (unsigned)a5);
    case __NR_set_mempolicy:      return sys_set_mempolicy((int)a0, a1, a2);
    case __NR_get_mempolicy:      return sys_get_mempolicy(a0, a1, a2, a3, a4);
    case __NR_migrate_pages:      return sys_migrate_pages((int)a0, a1, a2, a3);
    case __NR_move_pages:         return sys_move_pages((int)a0, a1, a2, a3, a4, (int)a5);
    case __NR_set_mempolicy_home_node: return sys_set_mempolicy_home_node(a0, a1, a2, a3);
    case __NR_prctl:              return sys_prctl((int)a0, a1, a2, a3, a4);
    case __NR_capget:             return sys_capget(a0, a1);
    case __NR_seccomp:            return sys_seccomp((unsigned)a0, (unsigned)a1, a2);
    case __NR_adjtimex:           return sys_adjtimex(a0, TIMEX_OLD);
    case __NR_futex_waitv:        return sys_futex_waitv(a0, (unsigned)a1, (unsigned)a2, a3, (int)a4);
    case __NR_futex_wake:         return sys_futex2_wake(a0, a1, (int)a2, (unsigned)a3);
    case __NR_futex_wait:         return sys_futex2_wait(a0, a1, a2, (unsigned)a3, a4, (int)a5);
    case __NR_futex_requeue:      return sys_futex2_requeue(a0, (unsigned)a1, (int)a2, (int)a3);
    case __NR_pivot_root:         return sys_pivot_root(a0, a1);
    case __NR_clock_adjtime:      return sys_clock_adjtime((int)a0, a1, TIMEX_OLD);
    case __NR_mq_open:            return sys_mq_open(a0, (int)a1, (uint32_t)a2, a3);
    case __NR_mq_unlink:          return sys_mq_unlink(a0);
    case __NR_mq_timedsend:       return sys_mq_timedsend((int)a0, a1, a2, (uint32_t)a3, a4);
    case __NR_mq_timedreceive:    return sys_mq_timedreceive((int)a0, a1, a2, a3, a4);
    case __NR_mq_notify:          return sys_mq_notify((int)a0, a1);
    case __NR_mq_getsetattr:      return sys_mq_getsetattr((int)a0, a1, a2);
    case __NR_capset:             return sys_capset(a0, a1);
    case __NR_setpriority:        return sys_priority((int)a0, (int)a1, 1, (int)a2);
    case __NR_setuid:             return sys_setuid((uint32_t)a0);
    case __NR_setgid:             return sys_setgid((uint32_t)a0);
    case __NR_setreuid:           return sys_setreuid((uint32_t)a0, (uint32_t)a1);
    case __NR_setregid:           return sys_setregid((uint32_t)a0, (uint32_t)a1);
    case __NR_setresuid:          return sys_setresuid((uint32_t)a0, (uint32_t)a1, (uint32_t)a2);
    case __NR_setresgid:          return sys_setresgid((uint32_t)a0, (uint32_t)a1, (uint32_t)a2);
    case __NR_setfsuid:           return sys_setfsuid((uint32_t)a0);
    case __NR_setfsgid:           return sys_setfsgid((uint32_t)a0);
    case __NR_setgroups:          return sys_setgroups((int)a0, a1);
    case __NR_getgroups:          return sys_getgroups((int)a0, a1);
    case __NR_getresuid:          return sys_getresid(0, a0, a1, a2);
    case __NR_getresgid:          return sys_getresid(1, a0, a1, a2);
    case __NR_getpriority:        return sys_priority((int)a0, (int)a1, 0, 0);
    case __NR_setrlimit:          return sys_prlimit(0, (int)a0, a1, 0);
    case __NR_ioprio_set:         return sys_ioprio((int)a0, (int)a1, 1, (int)a2);
    case __NR_ioprio_get:         return sys_ioprio((int)a0, (int)a1, 0, 0);
    case __NR_alarm:              return sys_alarm(a0);
    case __NR_getitimer:          return sys_getitimer((int)a0, a1);
    case __NR_setitimer:          return sys_setitimer((int)a0, a1, a2);
    case __NR_shmget:             return sys_shmget((int32_t)a0, a1, (int)a2);
    case __NR_shmat:              return sys_shmat((int)a0, a1, (int)a2);
    case __NR_shmctl:             return sys_shmctl_u((int)a0, (int)a1, a2);
    case __NR_shmdt:              return sys_shmdt(a0);
/* (powerpc's own, each where there is such a number) */
#ifdef __NR_ipc
    case __NR_ipc:                return sys_ipc((uint32_t)a0, a1, a2, a3, a4, a5);
#endif
#ifdef __NR_send
    case __NR_send:               return sys_sendto((long)a0, a1, a2, (int)a3, 0, 0);
#endif
#ifdef __NR_recv
    case __NR_recv:               return sys_recvfrom((long)a0, a1, a2, (int)a3, 0, 0);
#endif
#ifdef __NR__llseek
    case __NR__llseek: {
        int64_t at = sys_lseek((long)a0, (int64_t)(a1 << 32 | (uint32_t)a2), (int)a4);
        return at < 0 ? (long)at : put_user(at, a3);
    }
#endif
#ifdef __NR_ugetrlimit
    case __NR_ugetrlimit:         return sys_getrlimit((int)a0, a1);
#endif
#ifdef __NR_umount
    case __NR_umount:             return sys_umount(a0, 0);
#endif
#ifdef __NR_sync_file_range2
    case __NR_sync_file_range2:   return sys_sync_file_range((long)a0, (int64_t)a2, (int64_t)a3, (unsigned)a1);
#endif
    case __NR_semget:             return sys_semget((int32_t)a0, (int)a1, (int)a2);
    case __NR_semop:              return sys_semtimedop_u((int)a0, a1, a2, 0);
    case __NR_semtimedop:         return sys_semtimedop_u((int)a0, a1, a2, a3);
    case __NR_semctl:             return sys_semctl_u((int)a0, (int)a1, (int)a2, a3);
    case __NR_msgget:             return sys_msgget((int32_t)a0, (int)a1);
    case __NR_msgsnd:             return sys_msgsnd_u((int)a0, a1, (uint64_t)arg_long(a2), (int)a3);
    case __NR_msgrcv:             return sys_msgrcv_u((int)a0, a1, (uint64_t)arg_long(a2), arg_long(a3), (int)a4);
    case __NR_msgctl:             return sys_msgctl_u((int)a0, (int)a1, a2);
    case __NR_inotify_init:       return sys_inotify_init1(0);
    case __NR_inotify_init1:      return sys_inotify_init1((int)a0);
    case __NR_inotify_add_watch:  return sys_inotify_add_watch((int)a0, a1, (uint32_t)a2);
    case __NR_inotify_rm_watch:   return sys_inotify_rm_watch((int)a0, (int)a1);
    case __NR_timer_create:       return sys_timer_create((int)a0, a1, a2);
    case __NR_timer_settime:      return sys_timer_settime((int)a0, (int)a1, a2, a3);
    case __NR_timer_gettime:      return sys_timer_gettime((int)a0, a1);
    case __NR_timer_getoverrun:   return ptimer_getoverrun((int)a0);
    case __NR_timer_delete:       return ptimer_delete((int)a0);
    case __NR_sched_getaffinity:  return sys_sched_getaffinity((int)a0, a1, a2);
    case __NR_read:               return sys_read((long)a0, a1, a2);
    case __NR_write:              return sys_write((long)a0, a1, a2);
    case __NR_pread64:            return sys_pread((long)a0, a1, a2, a3, 0);
    case __NR_pwrite64:           return sys_pread((long)a0, a1, a2, a3, 1);
    case __NR_readv:              return sys_rwv((long)a0, a1, (long)a2, 0);
    case __NR_writev:             return sys_rwv((long)a0, a1, (long)a2, 1);
    case __NR_open:               return sys_openat(AT_FDCWD, a0, (int)a1, (uint32_t)a2);
    case __NR_openat:             return sys_openat((long)(int)a0, a1, (int)a2, (uint32_t)a3);
    case __NR_close:              return sys_close((long)a0);
    case __NR_lseek:              {
        int64_t at = sys_lseek((long)a0, (int64_t)a1, (int)a2);
        return UWORD == 4 && at > 0x7FFFFFFF ? -EOVERFLOW : (long)at;
    }
    case __NR_stat:               return sys_fstatat(AT_FDCWD, a0, a1, 0);
    case __NR_lstat:              return sys_fstatat(AT_FDCWD, a0, a1, AT_SYMLINK_NOFOLLOW);
    case __NR_fstat:              return sys_fstat((long)a0, a1);
    case __NR_newfstatat:         return sys_fstatat((long)(int)a0, a1, a2, (int)a3);
    case __NR_access:             return sys_faccessat(AT_FDCWD, a0, (int)a1, 0);
    case __NR_faccessat:          return sys_faccessat((long)(int)a0, a1, (int)a2, 0);
    case __NR_getdents64:         return sys_getdents64((long)a0, a1, a2);
    case __NR_mkdir:              return sys_mkdirat(AT_FDCWD, a0, (uint32_t)a1);
    case __NR_mkdirat:            return sys_mkdirat((long)(int)a0, a1, (uint32_t)a2);
    case __NR_unlink:             return sys_unlinkat(AT_FDCWD, a0, 0);
    case __NR_unlinkat:           return sys_unlinkat((long)(int)a0, a1, (int)a2);
    case __NR_chmod:              return sys_chmod(a0, (uint32_t)a1);
    case __NR_fchmod:             return sys_fchmod((long)a0, (uint32_t)a1);
    case __NR_ftruncate:          return sys_ftruncate((long)a0, (int64_t)a1);
    case __NR_getcwd:             return sys_getcwd(a0, a1);
    case __NR_chdir:              return sys_chdir(a0);
    case __NR_fchdir:             return sys_fchdir((long)a0);
    case __NR_dup:                return sys_fcntl((long)a0, F_DUPFD, 0);
    case __NR_dup2:               return sys_dup2((long)a0, (long)a1);
    case __NR_fcntl:              return sys_fcntl((long)a0, (int)a1, a2);
    case __NR_ioctl:              return sys_ioctl((long)a0, (uint32_t)a1, a2);   /* an unsigned int */
    case __NR_umask:              {
        uint32_t old = current->umask;
        fs_set_umask((uint32_t)a0 & 0777);
        return old;
    }
    case __NR_brk:                return sys_brk(a0);
#ifdef ARCH_S390_ABI                    /* (its arguments: six words in memory) */
    case __NR_mmap: {
        uint64_t m[6];
        if (copy_from_user(m, a0, sizeof m))
            return -EFAULT;
        return sys_mmap(m[0], m[1], (int)m[2], (int)m[3], (long)m[4], m[5]);
    }
#else
    case __NR_mmap:               return sys_mmap(a0, a1, (int)a2, (int)a3, (long)a4, a5);
#endif
#ifdef __NR_old_mmap                    /* (i386's first: its six arguments in memory, the offset in bytes) */
    case __NR_old_mmap: {
        uint32_t w[6];
        if (copy_from_user(w, a0, sizeof w))
            return -EFAULT;
        return w[5] & 4095 ? -EINVAL : sys_mmap(w[0], w[1], (int)w[2], (int)w[3], (long)(int32_t)w[4], w[5]);
    }
    case __NR_waitpid:            return proc_wait4((int)a0, a1, (int)a2, 0);
#endif
#ifdef __NR_socketcall
    case __NR_socketcall:         return sys_socketcall(tf, (unsigned)a0, a1);
#endif
#ifdef __NR_mmap2
    case __NR_mmap2:              return sys_mmap(a0, a1, (int)a2, (int)a3, (long)a4, a5 * 4096);  /* (32-bit arches: the offset in 4 KiB units) */
#endif
    case __NR_munmap:             return sys_munmap(a0, a1);
    case __NR_mremap:             return sys_mremap(a0, a1, a2, (int)a3, a4);
    case __NR_msync:              return sys_msync(a0, a1, (int)a2);
    case __NR_mincore:            return sys_mincore(a0, a1, a2);
    case __NR_mprotect:           return sys_mprotect(a0, a1, a2);
#ifdef __NR_pkey_alloc
    /* memory protection keys: none to give (as Linux on a CPU without
       them, whose one key is the default): pkey_alloc ENOSPC, pkey_free
       EINVAL, pkey_mprotect with -1 (no key) an mprotect */
    case __NR_pkey_alloc:         return a0 || (a1 & ~3ul) ? -EINVAL : -ENOSPC;
    case __NR_pkey_free:          return -EINVAL;
    case __NR_pkey_mprotect:      return (int)a3 != -1 ? -EINVAL : sys_mprotect(a0, a1, a2);
#endif
    case __NR_getrlimit:          return sys_getrlimit((int)a0, a1);
    case __NR_prlimit64:          return sys_prlimit((int)a0, (int)a1, a2, a3);
    case __NR_uname:              return sys_uname(a0);
    case __NR_sethostname:        return capable(CAP_SYS_ADMIN) ? set_name65(0, a0, a1) : -EPERM;
    case __NR_syslog:             return sys_syslog((int)a0, a1, (int)a2);
    case __NR_setdomainname:      return capable(CAP_SYS_ADMIN) ? set_name65(1, a0, a1) : -EPERM;
    case __NR_clock_gettime:      return sys_clock_gettime((int)a0, a1);
    case __NR_time:               return sys_time(a0);
    case __NR_getrandom:          return sys_getrandom(a0, a1, (unsigned)a2);
    case __NR_sigaltstack:        return sys_sigaltstack(a0, a1);
    case __NR_set_tid_address:
        current->clear_child_tid = a0;
        return pid_vnr(current->pid);
    case __NR_getpid:             return pid_vnr(current->tgid);
    case __NR_gettid:             return pid_vnr(current->pid);
    case __NR_getppid:            {                 /* 0: a parent outside the caller's pid namespace */
        struct proc *l = proc_leader(current);
        return l->parent ? pid_vnr(l->parent->tgid) : 0;
    }
    case __NR_futex:              return sys_futex(a0, (int)a1, (uint32_t)a2, a3, a4, (uint32_t)a5);
    case __NR_set_robust_list:
        if (a1 != 3 * UWORD)
            return -EINVAL;
        current->robust_head = a0;
        return 0;
    case __NR_get_robust_list:    return sys_get_robust_list((int)a0, a1, a2);
    case __NR_close_range:        return sys_close_range((unsigned)a0, (unsigned)a1, (unsigned)a2);
    case __NR_openat2:            return sys_openat2((long)(int)a0, a1, a2, a3);
    case __NR_fchmodat2:          return sys_fchmodat2((long)(int)a0, a1, (uint32_t)a2, (int)a3);
    case __NR_creat:              return sys_openat(AT_FDCWD, a0, 0101 | 01000, (uint32_t)a1);
    case __NR_utime:              return sys_utime(a0, a1);
    case __NR_getdents:           return sys_getdents_old((long)a0, a1, a2);
    case __NR_readahead:          return sys_advise((long)a0, 0, 0, -1);
    case __NR_fadvise64:          return sys_advise((long)a0, (int64_t)a1, (int64_t)a2, (int)a3);
    case __NR_sync_file_range:    return sys_sync_file_range((long)a0, (int64_t)a1, (int64_t)a2, (unsigned)a3);
    case __NR_restart_syscall:    return -EINTR;
    case __NR_sendmmsg:           return sys_mmsg((long)a0, a1, (unsigned)a2, (int)a3, 0, 0);
    case __NR_recvmmsg:           return sys_mmsg((long)a0, a1, (unsigned)a2, (int)a3, a4, 1);
    case __NR_vhangup:            return sys_vhangup();
    case __NR_kcmp:               return sys_kcmp((int)a0, (int)a1, (int)a2, a3, a4);
    case __NR_ptrace:             return sys_ptrace((long)a0, (int)a1, a2, a3);
    case __NR_process_vm_readv:   return sys_process_vm((int)a0, a1, a2, a3, a4, a5, 0);
    case __NR_process_vm_writev:  return sys_process_vm((int)a0, a1, a2, a3, a4, a5, 1);
    case __NR_rseq:               return -ENOSYS;
    case __NR_add_key:            return sys_add_key(a0, a1, a2, a3, (int32_t)a4);
    case __NR_request_key:        return sys_request_key(a0, a1, a2, (int32_t)a3);
    case __NR_keyctl:             return sys_keyctl((int)a0, a1, a2, a3, a4);
    /* not here, and probed by systemd for every unit (it falls back
       quietly, as on a Linux built without them): ENOSYS unlogged, so
       the log's unsupported calls are real gaps */
    case __NR_open_tree_attr:     return -ENOSYS;   /* (it falls back to open_tree + mount_setattr) */
    case __NR_bpf:                return sys_bpf((int)a0, a1, (unsigned)a2);
    case __NR_landlock_create_ruleset: return sys_landlock_create_ruleset(a0, a1, (uint32_t)a2);
    case __NR_landlock_add_rule:  return sys_landlock_add_rule((long)(int)a0, (int)a1, a2, (uint32_t)a3);
    case __NR_landlock_restrict_self: return sys_landlock_restrict_self((long)(int)a0, (uint32_t)a1);
    case __NR_getuid:             return userns_show(0, current->uid);
    case __NR_getgid:             return userns_show(1, current->gid);
    case __NR_geteuid:            return userns_show(0, current->euid);
    case __NR_getegid:            return userns_show(1, current->egid);
    case __NR_exit:               proc_exit((int)a0);
    case __NR_exit_group:         proc_exit_group((int)a0);
    }
    uint64_t a[6] = { a0, a1, a2, a3, a4, a5 };
    long r = arch_dispatch_args(tf, asked, a);
    if (r != -ENOSYS)
        return r;
    if (kprintf_ratelimit())
        kprintf("rainyday: pid %d (%s): unsupported syscall %llu (%#llx, %#llx, %#llx)\n",
                current->pid, current->name, asked, a0, a1, a2);
    return -ENOSYS;
}

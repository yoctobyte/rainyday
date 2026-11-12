/* Gibux: the Linux x86-64 syscall interface (the subset pxx and simple
   static programs use). Errors are returned as negative errno values.

   User pointers: a pointer is checked against the process's regions
   (uvm_range_ok / uvm_string_ok) and then used directly; pages that are not
   there yet are faulted in by the page-fault handler, as for the program. */
#include <stdint.h>
#include "proc.h"
#include "mm.h"
#include "fs.h"
#include "errno.h"
#include "console.h"
#include "kprintf.h"
#include "lib/string.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/x86.h"

#define SYS_read            0
#define SYS_write           1
#define SYS_open            2
#define SYS_close           3
#define SYS_stat            4
#define SYS_fstat           5
#define SYS_lstat           6
#define SYS_lseek           8
#define SYS_mmap            9
#define SYS_mprotect        10
#define SYS_munmap          11
#define SYS_brk             12
#define SYS_rt_sigaction    13
#define SYS_rt_sigprocmask  14
#define SYS_ioctl           16
#define SYS_pread64         17
#define SYS_pwrite64        18
#define SYS_readv           19
#define SYS_writev          20
#define SYS_access          21
#define SYS_dup             32
#define SYS_dup2            33
#define SYS_getpid          39
#define SYS_exit            60
#define SYS_uname           63
#define SYS_fcntl           72
#define SYS_ftruncate       77
#define SYS_getcwd          79
#define SYS_chdir           80
#define SYS_mkdir           83
#define SYS_unlink          87
#define SYS_chmod           90
#define SYS_fchmod          91
#define SYS_umask           95
#define SYS_getrlimit       97
#define SYS_getuid          102
#define SYS_getgid          104
#define SYS_geteuid         107
#define SYS_getegid         108
#define SYS_getppid         110
#define SYS_sigaltstack     131
#define SYS_arch_prctl      158
#define SYS_gettid          186
#define SYS_time            201
#define SYS_getdents64      217
#define SYS_set_tid_address 218
#define SYS_clock_gettime   228
#define SYS_exit_group      231
#define SYS_openat          257
#define SYS_mkdirat         258
#define SYS_newfstatat      262
#define SYS_unlinkat        263
#define SYS_faccessat       269
#define SYS_prlimit64       302
#define SYS_getrandom       318

#define ARCH_SET_GS 0x1001
#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003
#define ARCH_GET_GS 0x1004

#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

#define O_ACCMODE    3
#define O_WRONLY     1
#define O_RDWR       2
#define O_CREAT      0100
#define O_EXCL       0200
#define O_TRUNC      01000
#define O_APPEND     02000
#define O_DIRECTORY  0200000
#define O_CLOEXEC    02000000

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

#define TCGETS     0x5401
#define TIOCGWINSZ 0x5413

#define PATH_MAX 4096

/* ---- user memory ---------------------------------------------------- */

static int user_ok(uint64_t va, uint64_t n)
{
    return n == 0 || uvm_range_ok(current, va, n);
}

static int user_path(uint64_t va)
{
    return uvm_string_ok(current, va, PATH_MAX);
}

/* ---- descriptors ---------------------------------------------------- */

static struct file *fd_get(long fd)
{
    if (fd < 0 || fd >= NFILE)
        return 0;
    return current->files[fd];
}

static int fd_install(struct file *f, int lowest)
{
    for (int fd = lowest; fd < NFILE; fd++)
        if (!current->files[fd]) {
            current->files[fd] = f;
            return fd;
        }
    return -EMFILE;
}

/* the directory a *at() path is relative to */
static int at_dir(long dirfd, uint64_t path, struct inode **dir)
{
    if (*(const char *)path == '/' || (int)dirfd == AT_FDCWD) {
        *dir = current->cwd;
        return 0;
    }
    struct file *f = fd_get(dirfd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE || (f->inode->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    *dir = f->inode;
    return 0;
}

/* ---- files ---------------------------------------------------------- */

static long sys_openat(long dirfd, uint64_t path, int flags, uint32_t mode)
{
    if (!user_path(path))
        return -EFAULT;
    struct inode *dir, *ip;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    if (flags & O_CREAT) {
        r = fs_create(dir, (const char *)path, S_IFREG | (mode & 07777), &ip);
        if (r == -EEXIST && !(flags & O_EXCL))
            r = 0;
    } else {
        r = fs_lookup(dir, (const char *)path, &ip);
    }
    if (r < 0)
        return r;
    uint32_t type = ip->mode & S_IFMT;
    if ((flags & O_DIRECTORY) && type != S_IFDIR)
        return -ENOTDIR;
    if (type == S_IFDIR && (flags & O_ACCMODE) != 0)
        return -EISDIR;
    if ((flags & O_TRUNC) && type == S_IFREG && (flags & O_ACCMODE) != 0)
        fs_truncate(ip, 0);
    struct file *f = file_open_inode(ip, flags);
    if (!f)
        return -ENOMEM;
    int fd = fd_install(f, 0);
    if (fd < 0)
        file_close(f);
    return fd;
}

static long sys_close(long fd)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    current->files[fd] = 0;
    file_close(f);
    return 0;
}

static long file_read(struct file *f, uint64_t buf, uint64_t n, uint64_t *off)
{
    if ((f->flags & O_ACCMODE) == O_WRONLY)
        return -EBADF;
    if (f->kind == FILE_CONSOLE)
        return 0;                       /* no keyboard input yet: end of file */
    if ((f->inode->mode & S_IFMT) == S_IFDIR)
        return -EISDIR;
    long r = fs_read(f->inode, *off, (void *)buf, n);
    if (r > 0)
        *off += (uint64_t)r;
    return r;
}

static long file_write(struct file *f, uint64_t buf, uint64_t n, uint64_t *off)
{
    if ((f->flags & O_ACCMODE) == 0)
        return -EBADF;
    if (f->kind == FILE_CONSOLE) {
        const char *s = (const char *)buf;
        for (uint64_t i = 0; i < n; i++)
            console_putc(s[i]);
        return (long)n;
    }
    if (f->flags & O_APPEND)
        *off = f->inode->size;
    long r = fs_write(f->inode, *off, (const void *)buf, n);
    if (r > 0)
        *off += (uint64_t)r;
    return r;
}

static long sys_read(long fd, uint64_t buf, uint64_t n)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (!user_ok(buf, n))
        return -EFAULT;
    return file_read(f, buf, n, &f->off);
}

static long sys_write(long fd, uint64_t buf, uint64_t n)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (!user_ok(buf, n))
        return -EFAULT;
    return file_write(f, buf, n, &f->off);
}

static long sys_pread(long fd, uint64_t buf, uint64_t n, uint64_t off, int write)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE)
        return -ESPIPE;
    if (!user_ok(buf, n))
        return -EFAULT;
    return write ? file_write(f, buf, n, &off) : file_read(f, buf, n, &off);
}

struct iovec {
    uint64_t base, len;
};

static long sys_rwv(long fd, uint64_t iov, long count, int write)
{
    if (count < 0 || count > 1024)
        return -EINVAL;
    if (!user_ok(iov, (uint64_t)count * sizeof(struct iovec)))
        return -EFAULT;
    const struct iovec *v = (const struct iovec *)iov;
    long total = 0;
    for (long i = 0; i < count; i++) {
        long r = write ? sys_write(fd, v[i].base, v[i].len) : sys_read(fd, v[i].base, v[i].len);
        if (r < 0)
            return total ? total : r;
        total += r;
        if ((uint64_t)r < v[i].len)
            break;
    }
    return total;
}

static long sys_lseek(long fd, int64_t off, int whence)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE)
        return -ESPIPE;
    int64_t base;
    switch (whence) {
    case 0: base = 0; break;
    case 1: base = (int64_t)f->off; break;
    case 2: base = (int64_t)f->inode->size; break;
    default: return -EINVAL;
    }
    if (base + off < 0)
        return -EINVAL;
    f->off = (uint64_t)(base + off);
    return (long)f->off;
}

struct linux_stat {
    uint64_t dev, ino, nlink;
    uint32_t mode, uid, gid, pad0;
    uint64_t rdev;
    int64_t size, blksize, blocks;
    uint64_t atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    int64_t reserved[3];
};

static void fill_stat(struct inode *ip, struct linux_stat *st)
{
    memset(st, 0, sizeof *st);
    st->dev = 1;
    st->ino = ip->ino;
    st->nlink = ip->nlink;
    st->mode = ip->mode;
    st->size = (int64_t)ip->size;
    st->blksize = PAGE_SIZE;
    st->blocks = (int64_t)(ip->npages * (PAGE_SIZE / 512));
    st->atime = st->mtime = st->ctime = ip->mtime;
}

static struct inode console_inode = { .ino = 0, .mode = S_IFCHR | 0620, .nlink = 1 };

static long sys_fstat(long fd, uint64_t out)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (!user_ok(out, sizeof(struct linux_stat)))
        return -EFAULT;
    fill_stat(f->kind == FILE_CONSOLE ? &console_inode : f->inode, (struct linux_stat *)out);
    return 0;
}

/* symlinks are followed by stat and lstat alike for now */
static long sys_fstatat(long dirfd, uint64_t path, uint64_t out, int flags)
{
    if (!user_path(path))
        return -EFAULT;
    if (*(const char *)path == 0 && (flags & AT_EMPTY_PATH))
        return sys_fstat(dirfd, out);
    if (!user_ok(out, sizeof(struct linux_stat)))
        return -EFAULT;
    struct inode *dir, *ip;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    r = fs_lookup(dir, (const char *)path, &ip);
    if (r < 0)
        return r;
    fill_stat(ip, (struct linux_stat *)out);
    return 0;
}

static long sys_faccessat(long dirfd, uint64_t path)
{
    if (!user_path(path))
        return -EFAULT;
    struct inode *dir, *ip;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    return fs_lookup(dir, (const char *)path, &ip);    /* root may do anything */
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
    }
    return 0;
}

/* f->off counts entries: 0 is ".", 1 is "..", then the children in order */
static long sys_getdents64(long fd, uint64_t buf, uint64_t n)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE || (f->inode->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    if (!user_ok(buf, n))
        return -EFAULT;
    struct inode *dir = f->inode;
    struct dentry *d = dir->children;
    for (uint64_t i = 2; d && i < f->off; i++)
        d = d->next;
    uint64_t pos = 0;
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
            name = d->name;
            ip = d->inode;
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
        e->d_ino = ip->ino;
        e->d_off = (int64_t)f->off + 1;
        e->d_reclen = (uint16_t)reclen;
        e->d_type = dirent_type(ip->mode);
        memcpy(e->d_name, name, len + 1);
        pos += reclen;
        if (f->off >= 2)
            d = d->next;
        f->off++;
    }
    return (long)pos;
}

static long sys_mkdirat(long dirfd, uint64_t path, uint32_t mode)
{
    if (!user_path(path))
        return -EFAULT;
    struct inode *dir, *ip;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    return fs_create(dir, (const char *)path, S_IFDIR | (mode & 07777), &ip);
}

static long sys_unlinkat(long dirfd, uint64_t path, int flags)
{
    if (!user_path(path))
        return -EFAULT;
    if (flags & AT_REMOVEDIR)
        return -ENOSYS;                 /* rmdir: not yet */
    struct inode *dir;
    int r = at_dir(dirfd, path, &dir);
    if (r < 0)
        return r;
    return fs_unlink(dir, (const char *)path);
}

static long sys_chmod(uint64_t path, uint32_t mode)
{
    if (!user_path(path))
        return -EFAULT;
    struct inode *ip;
    int r = fs_lookup(current->cwd, (const char *)path, &ip);
    if (r < 0)
        return r;
    ip->mode = (ip->mode & S_IFMT) | (mode & 07777);
    return 0;
}

static long sys_fchmod(long fd, uint32_t mode)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_INODE)
        return -EPERM;
    f->inode->mode = (f->inode->mode & S_IFMT) | (mode & 07777);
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
    return fs_truncate(f->inode, (uint64_t)size);
}

static long sys_getcwd(uint64_t buf, uint64_t n)
{
    if (!user_ok(buf, n))
        return -EFAULT;
    return fs_path(current->cwd, (char *)buf, n);
}

static long sys_chdir(uint64_t path)
{
    if (!user_path(path))
        return -EFAULT;
    struct inode *ip;
    int r = fs_lookup(current->cwd, (const char *)path, &ip);
    if (r < 0)
        return r;
    if ((ip->mode & S_IFMT) != S_IFDIR)
        return -ENOTDIR;
    current->cwd = ip;
    return 0;
}

static long sys_dup2(long oldfd, long newfd)
{
    struct file *f = fd_get(oldfd);
    if (!f || newfd < 0 || newfd >= NFILE)
        return -EBADF;
    if (oldfd == newfd)
        return newfd;
    if (current->files[newfd])
        file_close(current->files[newfd]);
    current->files[newfd] = file_dup(f);
    return newfd;
}

static long sys_fcntl(long fd, int cmd, uint64_t arg)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    switch (cmd) {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC: {
        if (arg >= NFILE)
            return -EINVAL;
        int nfd = fd_install(f, (int)arg);
        if (nfd >= 0)
            file_dup(f);
        return nfd;
    }
    case F_GETFD:
    case F_SETFD:
        return 0;                       /* no exec yet, so close-on-exec is moot */
    case F_GETFL:
        return f->flags;
    case F_SETFL:
        f->flags = (f->flags & ~O_APPEND) | ((int)arg & O_APPEND);
        return 0;
    }
    return -EINVAL;
}

static long sys_ioctl(long fd, uint64_t req, uint64_t arg)
{
    struct file *f = fd_get(fd);
    if (!f)
        return -EBADF;
    if (f->kind != FILE_CONSOLE)
        return -ENOTTY;
    switch (req) {
    case TCGETS:                        /* a terminal, in its default modes */
        if (!user_ok(arg, 60))
            return -EFAULT;
        memset((void *)arg, 0, 60);
        return 0;
    case TIOCGWINSZ: {
        if (!user_ok(arg, 8))
            return -EFAULT;
        uint16_t *ws = (uint16_t *)arg;
        ws[0] = 25;
        ws[1] = 80;
        ws[2] = ws[3] = 0;
        return 0;
    }
    }
    return -EINVAL;
}

/* ---- memory --------------------------------------------------------- */

static long sys_brk(uint64_t addr)
{
    struct proc *p = current;
    struct vma *h = p->heap;
    if (addr < h->start)
        return (long)p->brk;
    uint64_t end = PAGE_ROUND_UP(addr);
    if (end > h->end) {
        /* the new part must not run into another region */
        for (struct vma *v = p->vmas; v; v = v->next)
            if (v != h && v->start < end && v->end > h->end)
                return (long)p->brk;
    } else {
        for (uint64_t va = end; va < h->end; va += PAGE_SIZE) {
            uint64_t pa = vm_unmap(p->pml4, va);
            if (pa)
                frame_free(pa);
        }
    }
    h->end = end;
    p->brk = addr;
    return (long)addr;
}

static long sys_mmap(uint64_t addr, uint64_t len, int prot, int flags, long fd, uint64_t off)
{
    (void)off;
    if (!(flags & MAP_ANONYMOUS) || (int)fd != -1)
        return -ENODEV;                 /* file mappings: not yet */
    if (len == 0 || len > USER_TOP)
        return -EINVAL;
    len = PAGE_ROUND_UP(len);
    struct proc *p = current;
    uint64_t va;
    if (flags & MAP_FIXED) {
        if ((addr & (PAGE_SIZE - 1)) || addr >= USER_TOP || len > USER_TOP - addr)
            return -EINVAL;
        va = addr;
        uvm_remove(p, va, va + len);
    } else {
        if (len > p->mmap_next || p->mmap_next - len < p->heap->end)
            return -ENOMEM;
        va = p->mmap_next - len;
        p->mmap_next = va;
    }
    int vprot = (prot & 7) ? (prot & 7) : PROT_READ;   /* PROT_NONE: still reserved */
    if (!uvm_new(p, va, va + len, vprot))
        return -ENOMEM;
    return (long)va;
}

static long sys_munmap(uint64_t addr, uint64_t len)
{
    if ((addr & (PAGE_SIZE - 1)) || len == 0 || addr >= USER_TOP)
        return -EINVAL;
    return uvm_remove(current, addr, addr + len) < 0 ? -ENOMEM : 0;
}

/* ---- the rest --------------------------------------------------------- */

struct rlimit {
    uint64_t cur, max;
};

static long sys_getrlimit(int resource, uint64_t out)
{
    if (!user_ok(out, sizeof(struct rlimit)))
        return -EFAULT;
    struct rlimit *r = (struct rlimit *)out;
    r->cur = r->max = ~0UL;             /* RLIM_INFINITY */
    if (resource == 3)                  /* RLIMIT_STACK */
        r->cur = USER_STACK_SIZE;
    else if (resource == 7)             /* RLIMIT_NOFILE */
        r->cur = r->max = NFILE;
    return 0;
}

static long sys_arch_prctl(int code, uint64_t addr)
{
    switch (code) {
    case ARCH_SET_FS: wrmsr(MSR_FS_BASE, addr); return 0;
    case ARCH_SET_GS: wrmsr(MSR_GS_BASE, addr); return 0;
    case ARCH_GET_FS:
        if (!user_ok(addr, 8)) return -EFAULT;
        *(uint64_t *)addr = rdmsr(MSR_FS_BASE);
        return 0;
    case ARCH_GET_GS:
        if (!user_ok(addr, 8)) return -EFAULT;
        *(uint64_t *)addr = rdmsr(MSR_GS_BASE);
        return 0;
    }
    return -EINVAL;
}

static void field(char *dst, const char *s)
{
    size_t n = strlen(s);
    memcpy(dst, s, n + 1);
}

static long sys_uname(uint64_t out)
{
    if (!user_ok(out, 6 * 65))
        return -EFAULT;
    char *u = (char *)out;
    memset(u, 0, 6 * 65);
    field(u + 0 * 65, "Linux");         /* what programs test for */
    field(u + 1 * 65, "gibux");
    field(u + 2 * 65, "6.0.0-gibux");
    field(u + 3 * 65, "Gibux rung 3");
    field(u + 4 * 65, "x86_64");
    return 0;
}

static long sys_clock_gettime(int clock, uint64_t out)
{
    (void)clock;
    if (!user_ok(out, 16))
        return -EFAULT;
    memset((void *)out, 0, 16);         /* no clock yet */
    return 0;
}

static long sys_getrandom(uint64_t buf, uint64_t n)
{
    static uint64_t x = 0x9E3779B97F4A7C15UL;   /* no entropy source yet */
    if (!user_ok(buf, n))
        return -EFAULT;
    unsigned char *b = (unsigned char *)buf;
    for (uint64_t i = 0; i < n; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        b[i] = (unsigned char)x;
    }
    return (long)n;
}

long syscall_dispatch(struct trapframe *tf)
{
    uint64_t a0 = tf->rdi, a1 = tf->rsi, a2 = tf->rdx, a3 = tf->r10, a4 = tf->r8, a5 = tf->r9;

    switch (tf->rax) {
    case SYS_read:           return sys_read((long)a0, a1, a2);
    case SYS_write:          return sys_write((long)a0, a1, a2);
    case SYS_pread64:        return sys_pread((long)a0, a1, a2, a3, 0);
    case SYS_pwrite64:       return sys_pread((long)a0, a1, a2, a3, 1);
    case SYS_readv:          return sys_rwv((long)a0, a1, (long)a2, 0);
    case SYS_writev:         return sys_rwv((long)a0, a1, (long)a2, 1);
    case SYS_open:           return sys_openat(AT_FDCWD, a0, (int)a1, (uint32_t)a2);
    case SYS_openat:         return sys_openat((long)(int)a0, a1, (int)a2, (uint32_t)a3);
    case SYS_close:          return sys_close((long)a0);
    case SYS_lseek:          return sys_lseek((long)a0, (int64_t)a1, (int)a2);
    case SYS_stat:
    case SYS_lstat:          return sys_fstatat(AT_FDCWD, a0, a1, 0);
    case SYS_fstat:          return sys_fstat((long)a0, a1);
    case SYS_newfstatat:     return sys_fstatat((long)(int)a0, a1, a2, (int)a3);
    case SYS_access:         return sys_faccessat(AT_FDCWD, a0);
    case SYS_faccessat:      return sys_faccessat((long)(int)a0, a1);
    case SYS_getdents64:     return sys_getdents64((long)a0, a1, a2);
    case SYS_mkdir:          return sys_mkdirat(AT_FDCWD, a0, (uint32_t)a1);
    case SYS_mkdirat:        return sys_mkdirat((long)(int)a0, a1, (uint32_t)a2);
    case SYS_unlink:         return sys_unlinkat(AT_FDCWD, a0, 0);
    case SYS_unlinkat:       return sys_unlinkat((long)(int)a0, a1, (int)a2);
    case SYS_chmod:          return sys_chmod(a0, (uint32_t)a1);
    case SYS_fchmod:         return sys_fchmod((long)a0, (uint32_t)a1);
    case SYS_ftruncate:      return sys_ftruncate((long)a0, (int64_t)a1);
    case SYS_getcwd:         return sys_getcwd(a0, a1);
    case SYS_chdir:          return sys_chdir(a0);
    case SYS_dup:            return sys_fcntl((long)a0, F_DUPFD, 0);
    case SYS_dup2:           return sys_dup2((long)a0, (long)a1);
    case SYS_fcntl:          return sys_fcntl((long)a0, (int)a1, a2);
    case SYS_ioctl:          return sys_ioctl((long)a0, a1, a2);
    case SYS_umask:          return 022;
    case SYS_brk:            return sys_brk(a0);
    case SYS_mmap:           return sys_mmap(a0, a1, (int)a2, (int)a3, (long)a4, a5);
    case SYS_munmap:         return sys_munmap(a0, a1);
    case SYS_mprotect:       return 0;  /* pages stay as mapped */
    case SYS_getrlimit:      return sys_getrlimit((int)a0, a1);
    case SYS_prlimit64:      return a2 ? -EPERM : (a3 ? sys_getrlimit((int)a1, a3) : 0);
    case SYS_arch_prctl:     return sys_arch_prctl((int)a0, a1);
    case SYS_uname:          return sys_uname(a0);
    case SYS_clock_gettime:  return sys_clock_gettime((int)a0, a1);
    case SYS_time:           return 0;
    case SYS_getrandom:      return sys_getrandom(a0, a1);
    case SYS_rt_sigaction:
    case SYS_rt_sigprocmask:
    case SYS_sigaltstack:    return 0;  /* no signals yet: accept and ignore */
    case SYS_set_tid_address:
    case SYS_getpid:
    case SYS_gettid:         return current->pid;
    case SYS_getppid:        return 0;
    case SYS_getuid:
    case SYS_getgid:
    case SYS_geteuid:
    case SYS_getegid:        return 0;
    case SYS_exit:
    case SYS_exit_group:     proc_exit((int)a0);
    }
    kprintf("gibux: unsupported syscall %lu (%#lx, %#lx, %#lx)\n", tf->rax, a0, a1, a2);
    return -ENOSYS;
}

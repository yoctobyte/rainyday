/* Gibux: files. One filesystem for now, a RAM filesystem (ramfs) filled
   from the initramfs at boot; open files; the console as a file. */
#ifndef GIBUX_FS_H
#define GIBUX_FS_H

#include <stdint.h>
#include <stddef.h>

#define S_IFMT   0170000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_IFCHR  0020000
#define S_IFLNK  0120000

struct dentry;

struct inode {
    uint64_t ino;
    uint32_t mode;              /* type and permission bits, as in st_mode */
    uint32_t nlink;
    uint64_t size;
    uint64_t mtime;
    /* regular file: data in whole pages (physical frames), grown on write */
    uint64_t *pages;
    uint64_t npages, cap;
    /* directory: its entries; parent for ".." */
    struct dentry *children;
    struct inode *parent;
    char *link;                 /* symlink target */
    uint32_t rdev;              /* device node: (major << 8) | minor */
    /* a generated file (procfs): its contents, or a symlink's target, come
       from gen(ip, buf, size) at read time; arg says whose (a pid) */
    long (*gen)(struct inode *ip, char *buf, size_t n);
    int arg;
};

struct dentry {
    char *name;
    struct inode *inode;
    struct dentry *next;
};

#define FILE_INODE   1             /* a ramfs regular file or directory */
#define FILE_CONSOLE 2             /* the terminal (tty.c) */
#define FILE_PIPE    3             /* one end of a pipe (pipe.c) */
#define FILE_NULL    4             /* /dev/null */
#define FILE_ZERO    5             /* /dev/zero */
#define FILE_RANDOM  6             /* /dev/urandom, /dev/random */
#define FILE_SOCKET  7             /* net/socket.c */

struct pipe;
struct socket;

struct file {
    int kind;
    int refs;
    int flags;                  /* open(2) flags */
    uint64_t off;
    struct inode *inode;        /* also for device nodes, for fstat */
    struct pipe *pipe;
    int pipe_write;             /* which end */
    struct socket *sock;
};

/* device numbers */
#define DEV(major, minor) (((major) << 8) | (minor))
#define DEV_NULL    DEV(1, 3)
#define DEV_ZERO    DEV(1, 5)
#define DEV_RANDOM  DEV(1, 8)
#define DEV_URANDOM DEV(1, 9)
#define DEV_TTY     DEV(5, 0)
#define DEV_CONSOLE DEV(5, 1)
#define DEV_TTYS0   DEV(4, 64)

/* ramfs */
void fs_init(void);
struct inode *fs_root(void);
int fs_lookup(struct inode *cwd, const char *path, struct inode **out);
int fs_create(struct inode *cwd, const char *path, uint32_t mode, struct inode **out);
int fs_unlink(struct inode *cwd, const char *path);
int fs_symlink(struct inode *cwd, const char *path, const char *target);
long fs_read(struct inode *ip, uint64_t off, void *buf, uint64_t n);
long fs_write(struct inode *ip, uint64_t off, const void *buf, uint64_t n);
int fs_truncate(struct inode *ip, uint64_t size);
int fs_path(struct inode *dir, char *buf, size_t n);   /* the absolute path of a directory */
int fs_lookup_nofollow(struct inode *cwd, const char *path, struct inode **out);
int fs_rmdir(struct inode *cwd, const char *path);
int fs_link(struct inode *cwd, const char *oldpath, const char *newpath);
int fs_rename(struct inode *cwd, const char *oldpath, const char *newpath);
int fs_mknod(struct inode *cwd, const char *path, uint32_t mode, uint32_t rdev);

/* initramfs: a cpio archive in the newc format */
int initramfs_load(const void *archive, uint64_t size);

/* open files */
struct file *file_open_inode(struct inode *ip, int flags);   /* also device nodes */
struct file *file_console(void);
struct file *file_dup(struct file *f);
void file_close(struct file *f);

/* descriptors of the current process (syscall.c) */
struct file *fd_get(long fd);
int fd_install(struct file *f, int lowest, int cloexec);

/* pipes (pipe.c) */
int pipe_create(struct file **rd, struct file **wr);
long pipe_read(struct pipe *pp, char *buf, uint64_t n, int nonblock);
long pipe_write(struct pipe *pp, const char *buf, uint64_t n, int nonblock);
void pipe_close(struct pipe *pp, int write_end);
int pipe_poll(struct pipe *pp, int write_end);  /* POLL* bits */

/* the terminal (tty.c), on the serial console */
void tty_input(char c);                         /* from the receive interrupt */
long tty_read(char *buf, uint64_t n, int nonblock);
long tty_write(const char *buf, uint64_t n);
long tty_ioctl(uint64_t req, uint64_t arg);
int tty_poll(void);
void tty_set_pgrp(int pgid);

#define POLLIN   0x001
#define POLLPRI  0x002
#define POLLOUT  0x004
#define POLLERR  0x008
#define POLLHUP  0x010
#define POLLNVAL 0x020

extern int poll_chan;

/* /proc (procfs.c) */
struct proc;
void procfs_init(void);
void procfs_add(struct proc *p);
void procfs_remove(int pid);           /* woken whenever any file may have become ready */

#endif

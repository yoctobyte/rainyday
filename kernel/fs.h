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
};

struct dentry {
    char *name;
    struct inode *inode;
    struct dentry *next;
};

#define FILE_INODE   1
#define FILE_CONSOLE 2

struct file {
    int kind;
    int refs;
    int flags;                  /* open(2) flags */
    uint64_t off;
    struct inode *inode;
};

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

/* initramfs: a cpio archive in the newc format */
int initramfs_load(const void *archive, uint64_t size);

/* open files */
struct file *file_open_inode(struct inode *ip, int flags);
struct file *file_console(void);
struct file *file_dup(struct file *f);
void file_close(struct file *f);

#endif

/* Rainyday: filesystems served by a process (fs/fuse.c, the FUSE unit):
   /dev/fuse, and the "fuse" filesystem a mount makes of one. */
#ifndef RAINYDAY_FUSE_H
#define RAINYDAY_FUSE_H

#include <stdint.h>
#include "config.h"

struct file;
struct inode;

#ifdef CONFIG_FUSE
int fuse_open(struct file **out, int flags);    /* /dev/fuse: a new connection */
long fuse_dev_read(struct file *f, void *buf, uint64_t n);
long fuse_dev_next_len(struct file *f); /* the next request's size, waited for (as a read) */
long fuse_dev_write(struct file *f, const void *buf, uint64_t n);
int fuse_dev_poll(struct file *f);
void fuse_dev_close(struct file *f);
/* mount(2)'s data ("fd=N,rootmode=M,user_id=U,group_id=G"): the root */
int fuse_mount(const char *opts, struct inode **root);
void fuse_umount(struct inode *root);   /* its last mount gone: the server is told (ENODEV) */
int fuse_inode(const struct inode *ip);
int fuse_statfs(struct inode *root, uint64_t *bsize, uint64_t *blocks, uint64_t *bfree, uint64_t *bavail,
                uint64_t *files, uint64_t *ffree);
#define FUSE_DEV_MAX (2u << 20)         /* the most one read or write of /dev/fuse moves (one message) */
#else
static inline int fuse_open(struct file **out, int flags) { (void)out; (void)flags; return -19; }
static inline long fuse_dev_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -22; }
static inline long fuse_dev_next_len(struct file *f) { (void)f; return -19; }
static inline long fuse_dev_write(struct file *f, const void *buf, uint64_t n)
{ (void)f; (void)buf; (void)n; return -22; }
static inline int fuse_dev_poll(struct file *f) { (void)f; return 0; }
static inline void fuse_dev_close(struct file *f) { (void)f; }
static inline int fuse_mount(const char *opts, struct inode **root) { (void)opts; (void)root; return -19; }
static inline void fuse_umount(struct inode *root) { (void)root; }
static inline int fuse_inode(const struct inode *ip) { (void)ip; return 0; }
static inline int fuse_statfs(struct inode *root, uint64_t *bsize, uint64_t *blocks, uint64_t *bfree,
                              uint64_t *bavail, uint64_t *files, uint64_t *ffree)
{ (void)root; (void)bsize; (void)blocks; (void)bfree; (void)bavail; (void)files; (void)ffree; return -19; }
#define FUSE_DEV_MAX 65536u
#endif

#endif

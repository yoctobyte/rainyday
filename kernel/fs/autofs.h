/* Rainyday: autofs (fs/autofs.c) */
#ifndef RAINYDAY_AUTOFS_H
#define RAINYDAY_AUTOFS_H
#include <stdint.h>
struct inode;
struct file;
int autofs_mount(const char *opts, struct inode **root);
void autofs_umount(struct inode *root);
/* a walk going into ip: when it is an autofs root not yet mounted over,
   the daemon asked and waited for (0, or why not: -ENOENT, -EINTR) */
int autofs_trigger(struct inode *ip);
int autofs_dev_open(struct file **out, int flags);
long autofs_dev_ioctl(struct file *f, uint64_t req, unsigned long arg);
#endif

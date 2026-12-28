#pragma once
/* overlayfs (fs/overlay.c), for fs/mount.c; without CONFIG_OVERLAY a mount
   of one is ENODEV */
#include "config.h"
#include "../fs.h"

#ifdef CONFIG_OVERLAY
int ovl_mount(const char *opts, int *ro, struct inode **root);
void ovl_umount(struct inode *root, int gone);  /* its last mount went; gone: nothing in it is used */
int ovl_uses(const void *sb);                   /* a layer of one is on this filesystem */
int ovl_uses_dev(uint32_t dev);                 /* ... on the RAM filesystem with this st_dev */
const char *ovl_opts(const struct inode *root);
struct inode *ovl_top(const struct inode *root);
#else
static inline int ovl_mount(const char *opts, int *ro, struct inode **root) { (void)opts; (void)ro; (void)root; return -19; }
static inline void ovl_umount(struct inode *root, int gone) { (void)root; (void)gone; }
static inline int ovl_uses(const void *sb) { (void)sb; return 0; }
static inline int ovl_uses_dev(uint32_t dev) { (void)dev; return 0; }
static inline const char *ovl_opts(const struct inode *root) { (void)root; return ""; }
static inline struct inode *ovl_top(const struct inode *root) { return (struct inode *)root; }
#endif

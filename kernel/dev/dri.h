/* Rainyday: DRM devices served by a process (dev/dri.c; the unit
   CONFIG_DRI). Off, the nodes never appear and opening major 226 fails. */
#ifndef RAINYDAY_DEV_DRI_H
#define RAINYDAY_DEV_DRI_H
#include <stdint.h>
#include "config.h"

#define DRI_MAJOR 226                   /* /dev/dri/cardN, renderD(128+N): Linux's */
#define VIDEO_MAJOR 81                  /* /dev/videoN: served the same way (DRIHOST_KIND_VIDEO) */
#define SOUND_MAJOR 116                 /* /dev/snd/...: and these (DRIHOST_KIND_SOUND) */
struct file;

#ifdef CONFIG_DRI
int dri_open(uint32_t rdev, struct file **out, int flags);
void dri_close(struct file *f);
long dri_ioctl(struct file *f, uint64_t req, uint32_t cmd, unsigned long arg);
long dri_read(struct file *f, void *buf, uint64_t n);
int dri_poll(struct file *f);
long dri_mmap(struct file *f, uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff,
              uint64_t *pa, int *wc, struct file **devf);   /* devf: a gated device's memory, its file (held) */
int drihost_open(struct file **out, int flags);
void drihost_close(struct file *f);
long drihost_read(struct file *f, void *buf, uint64_t n);
long drihost_write(struct file *f, const void *buf, uint64_t n);
long drihost_ioctl(struct file *f, uint64_t req, unsigned long arg);
int drihost_poll(struct file *f);
void dri_make_nodes(void);
/* fences and buffers (dev/dribuf.c) */
struct proc;
struct mm;
struct drihost_dmabuf;
long dribuf_fence_new(const void *owner, int cloexec);
long dribuf_fence_signal(const void *owner, long fd, int32_t status);
void dribuf_owner_gone(const void *owner);
long dribuf_dmabuf_new(const void *owner, const struct drihost_dmabuf *a, int cloexec);
void dri_buf_gone(const void *owner, uint64_t id);
uint64_t dribuf_id(struct file *f);
int64_t dribuf_lseek(struct file *f, int64_t off, int whence);
long dribuf_mmap(struct file *f, uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff,
                 uint64_t *pa, int *wc, struct file **devf);
long dribuf_ioctl(struct file *f, uint64_t req, unsigned long arg);
int dribuf_poll(struct file *f);
void dribuf_close(struct file *f);
long dribuf_userptr(struct proc *t, struct mm *m, uint64_t addr, uint64_t len, int write, int cloexec);
#else
static inline int dri_open(uint32_t rdev, struct file **out, int flags) { (void)rdev; (void)out; (void)flags; return -6; }
static inline void dri_close(struct file *f) { (void)f; }
static inline long dri_ioctl(struct file *f, uint64_t req, uint32_t cmd, unsigned long arg) { (void)f; (void)req; (void)cmd; (void)arg; return -25; }
static inline long dri_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline int dri_poll(struct file *f) { (void)f; return 0; }
static inline long dri_mmap(struct file *f, uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff,
                            uint64_t *pa, int *wc, struct file **devf)
{ (void)f; (void)len; (void)prot; (void)off; (void)mapf; (void)foff; (void)pa; (void)wc; (void)devf; return -19; }
static inline int drihost_open(struct file **out, int flags) { (void)out; (void)flags; return -6; }
static inline void drihost_close(struct file *f) { (void)f; }
static inline long drihost_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long drihost_write(struct file *f, const void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long drihost_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline int drihost_poll(struct file *f) { (void)f; return 0; }
static inline void dri_make_nodes(void) {}
/* (no fences or buffers are ever made: these see none) */
static inline int64_t dribuf_lseek(struct file *f, int64_t off, int whence) { (void)f; (void)off; (void)whence; return -29; }
static inline long dribuf_mmap(struct file *f, uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff,
                               uint64_t *pa, int *wc, struct file **devf)
{ (void)f; (void)len; (void)prot; (void)off; (void)mapf; (void)foff; (void)pa; (void)wc; (void)devf; return -19; }
static inline long dribuf_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline int dribuf_poll(struct file *f) { (void)f; return 0; }
static inline void dribuf_close(struct file *f) { (void)f; }
#endif
#endif

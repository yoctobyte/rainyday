/* Rainyday: /dev/fb0 (dev/fb.c, the FB unit). */
#ifndef RAINYDAY_DEV_FB_H
#define RAINYDAY_DEV_FB_H

#include <stdint.h>
#include "config.h"

#ifdef CONFIG_FB
int fb_present(void);
uint64_t fb_size(void);                 /* its memory, in bytes */
long fb_rw(uint64_t *off, void *buf, uint64_t n, int write);
long fb_ioctl(uint64_t req, unsigned long arg);
long fb_mmap(uint64_t len, int prot, uint64_t off);   /* its address, or -errno */
/* the device holding [pa, pa+len) went to the device gate: /dev/fb0 is
   gone if the framebuffer is there (new opens refused) */
void fb_gated(uint64_t pa, uint64_t len);
void fb_ungated(uint64_t pa, uint64_t len);   /* back from the gate: /dev/fb0 again */
#else
static inline void fb_gated(uint64_t pa, uint64_t len) { (void)pa; (void)len; }
static inline void fb_ungated(uint64_t pa, uint64_t len) { (void)pa; (void)len; }
static inline int fb_present(void) { return 0; }
static inline uint64_t fb_size(void) { return 0; }
static inline long fb_rw(uint64_t *off, void *buf, uint64_t n, int write)
{ (void)off; (void)buf; (void)n; (void)write; return -19; }
static inline long fb_ioctl(uint64_t req, unsigned long arg) { (void)req; (void)arg; return -25; }
static inline long fb_mmap(uint64_t len, int prot, uint64_t off)
{ (void)len; (void)prot; (void)off; return -19; }
#endif

#endif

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
struct file;
long fb_mmap(uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff, uint64_t *pa,
             struct file **devf);  /* devf: the card's driver, when fb0 is in its memory (held) */
/* a display driver's console buffer as /dev/fb0 (dev/dri.c): in the card's
   memory (pa), or in a memfd (mf at moff, mapped at va); detach: gone */
void fb_driver_attach(uint64_t pa, struct file *mf, uint64_t moff, void *va, uint32_t w, uint32_t h,
                      uint32_t pitch);
void fb_driver_detach(void);
int fb_driver_drawn(void);              /* (in memory) written or mapped since asked: show it */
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
struct file;
static inline long fb_mmap(uint64_t len, int prot, uint64_t off, struct file **mapf, uint64_t *foff, uint64_t *pa,
                           struct file **devf)
{ (void)len; (void)prot; (void)off; (void)mapf; (void)foff; (void)pa; (void)devf; return -19; }
static inline void fb_driver_attach(uint64_t pa, struct file *mf, uint64_t moff, void *va, uint32_t w,
                                    uint32_t h, uint32_t pitch)
{ (void)pa; (void)mf; (void)moff; (void)va; (void)w; (void)h; (void)pitch; }
static inline void fb_driver_detach(void) { }
static inline int fb_driver_drawn(void) { return 0; }
#endif

#endif

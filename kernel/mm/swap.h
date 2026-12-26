/* Rainyday: swap (mm/swap.c, ticket 0216). A program's private pages,
   when memory runs short, go out compressed into RAM (zram's pages) and
   come back at their next touch; the page table entry meanwhile holds the
   swap entry (vm_set_soft). */
#ifndef RAINYDAY_SWAP_H
#define RAINYDAY_SWAP_H

#include <stdint.h>
#include "config.h"

struct proc;
struct vma;
struct memcg;
struct mm;

/* pagemap's word for a page that is out (Linux's): bit 62, the swap type
   (the area) in bits 0-4, the offset (the slot) in 5-54, shown to
   CAP_SYS_ADMIN only (as since Linux 5.14) */
static inline uint64_t swap_pagemap(uint64_t sv, int offsets)
{
    uint64_t v = sv - 1;
    return 1ULL << 62 | ((v >> 32) & 31) | (offsets ? (v & 0xFFFFFFFFu) << 5 : 0);
}
struct blkdev;
struct inode;

#define ZRAM_MAJOR 252                  /* block major (Linux's is dynamic; 252 is what it usually gets) */

enum { ZA_DISKSIZE, ZA_ALGO, ZA_RESET, ZA_INITSTATE, ZA_MM_STAT, ZA_MEM_LIMIT, ZA_MAX_STREAMS, ZA_N };
enum { ZS_ENABLED, ZS_MAX_POOL, ZS_ACCEPT, ZS_COMPRESSOR, ZS_N };      /* /sys/module/zswap/parameters/ */

#ifdef CONFIG_SWAP
#define SWAP 1
extern int swap_used;                   /* a page went out since boot: exits and forks look for entries */
uint64_t swap_reclaim(uint64_t want, struct memcg *of);         /* pages put out (0: none could be) */
int swap_in(struct proc *p, uint64_t va, uint64_t sv);   /* the page back at va: 0, -ENOMEM */
void swap_ref(uint64_t sv);             /* one more entry names it (a fork) */
void swap_put(uint64_t sv);             /* one fewer: freed with the last */
void swap_drop_range(uint64_t pml4, uint64_t lo, uint64_t hi);  /* [lo, hi)'s entries let go */
long swap_on(const char *path, int flags);
long swap_off(const char *path);
long swap_proc_swaps(char *buf, uint64_t n);     /* /proc/swaps */
void swap_totals(uint64_t *total_kb, uint64_t *free_kb);
void swap_counts(uint64_t *in, uint64_t *out);   /* pswpin, pswpout */
void zram_init(void);
long zram_attr(struct blkdev *d, int which, uint64_t off, void *buf, uint64_t n, int write);    /* /sys/block/zramN/ */
long zswap_param(int which, uint64_t off, void *buf, uint64_t n, int write);
int swap_wait(void);
/* hibernation into a swap area whose header is at sector hs of rd (0: the
   device itself; a swap file's: resume_offset) */
int swap_hib_begin(struct blkdev *rd, uint64_t hs, struct blkdev *win);  /* 1 the image to *win (free slots), 0 no swap area there */
void swap_hib_end(void);                /* back (or it failed): those slots free, the signature back */
int swap_hib_window(struct blkdev *rd, uint64_t hs, struct blkdev *win); /* at boot: 1, an image there, at *win */
void swap_hib_clear(struct blkdev *rd, uint64_t hs); /* at boot, none taken back: the signature back */
uint64_t swap_pages_of(struct mm *mm);  /* its pages that are out (VmSwap) */
void swap_zcounts(uint64_t *zin, uint64_t *zout, uint64_t *wb);   /* vmstat's zswpin, zswpout, zswpwb */
int swap_holds(struct blkdev *d);       /* a swap area on d, on its disk, or on a partition of it */
#else
#define SWAP 0
#define swap_used 0
static inline uint64_t swap_reclaim(uint64_t want, struct memcg *of) { (void)want; (void)of; return 0; }
static inline int swap_in(struct proc *p, uint64_t va, uint64_t sv)
{ (void)p; (void)va; (void)sv; return -1; }
static inline void swap_ref(uint64_t sv) { (void)sv; }
static inline void swap_put(uint64_t sv) { (void)sv; }
static inline void swap_drop_range(uint64_t pml4, uint64_t lo, uint64_t hi) { (void)pml4; (void)lo; (void)hi; }
static inline void swap_totals(uint64_t *t, uint64_t *f) { *t = *f = 0; }
static inline void swap_counts(uint64_t *i, uint64_t *o) { *i = *o = 0; }
static inline void zram_init(void) { }
static inline int swap_holds(struct blkdev *d) { (void)d; return 0; }
static inline long swap_on(const char *path, int flags) { (void)path; (void)flags; return -38; }   /* ENOSYS */
static inline long swap_off(const char *path) { (void)path; return -38; }
static inline long swap_proc_swaps(char *buf, uint64_t n) { (void)buf; (void)n; return 0; }
static inline int swap_wait(void) { return 0; }
static inline int swap_hib_begin(struct blkdev *rd, uint64_t hs, struct blkdev *win) { (void)rd; (void)hs; (void)win; return 0; }
static inline void swap_hib_end(void) { }
static inline int swap_hib_window(struct blkdev *rd, uint64_t hs, struct blkdev *win) { (void)rd; (void)hs; (void)win; return 0; }
static inline void swap_hib_clear(struct blkdev *rd, uint64_t hs) { (void)rd; (void)hs; }
static inline uint64_t swap_pages_of(struct mm *mm) { (void)mm; return 0; }
static inline void swap_zcounts(uint64_t *a, uint64_t *b, uint64_t *c) { *a = *b = *c = 0; }
static inline long zswap_param(int which, uint64_t off, void *buf, uint64_t n, int write)
{ (void)which; (void)off; (void)buf; (void)n; (void)write; return -19; }
static inline long zram_attr(struct blkdev *d, int which, uint64_t off, void *buf, uint64_t n, int write)
{ (void)d; (void)which; (void)off; (void)buf; (void)n; (void)write; return -19; }  /* ENODEV */
#endif

#endif

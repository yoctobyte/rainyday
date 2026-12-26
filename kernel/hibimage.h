/* Rainyday: a hibernation image (hibimage.c), and what the arch gives for it
   (asm/hib.h: ARCH_HIB_TOP, the end of the memory arch_hib_go can reach). */
#ifndef RAINYDAY_HIBIMAGE_H
#define RAINYDAY_HIBIMAGE_H

#include <stdint.h>

struct blkdev;

/* the pages that wait for the last step: nodes of a frame each, by the direct
   map's addresses (0: the last); a pair is where to, where from */
struct hib_node { uint64_t next, count; uint64_t pair[255][2]; };

void hib_sum_add(const void *p, uint64_t n);    /* what tells this kernel, as loaded, from another */
uint64_t hib_ram_top(void);             /* the end of the highest RAM */
void hib_skip_make(void);               /* before the CPU's state is saved: what need not be written */
int hib_write(struct blkdev *d);        /* the image to d, polled; 0, or -errno */
void hib_load(struct blkdev *d);        /* at boot: taken back (no return), or none there, or not to be had (said) */

/* the arch's: */
int arch_hib_region(int i, uint64_t *lo, uint64_t *hi);  /* the i-th piece of memory (whole pages) that boot.mmap leaves out; 0: no more */
int arch_hib_prepare(void);             /* the frames arch_hib_go needs; -1: no memory (nothing is lost yet) */
void arch_hib_go(struct hib_node *list) __attribute__((noreturn));      /* all quiet, the list copied, the image woken */

#endif

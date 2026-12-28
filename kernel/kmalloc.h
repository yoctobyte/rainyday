/* Rainyday: kernel heap. Small blocks from per-size free lists, large ones from
   the vmalloc area (virtually contiguous, physically scattered pages). */
#ifndef RAINYDAY_KMALLOC_H
#define RAINYDAY_KMALLOC_H

#include <stddef.h>
#include <stdint.h>

/* (the sizes 64 bits on every arch: a 32-bit size_t would cut a product
   that is too large to a small block) */
void *kmalloc(uint64_t n);
void *kzalloc(uint64_t n);
void kfree(void *p);
void *krealloc(void *p, uint64_t n);
char *kstrdup(const char *s);

struct kmalloc_stats {
    uint64_t slab_frames;               /* frames carved into small blocks */
    uint64_t vmalloc_pages;             /* pages of large blocks, live */
    uint64_t vmalloc_used;              /* bytes of the vmalloc area handed out so far */
    uint64_t small_live;                /* small blocks not freed */
};
void kmalloc_stats(struct kmalloc_stats *s);
extern int kmalloc_poison;              /* kmalloc.poison=1: freed blocks filled, checked on reuse */
void kmalloc_poison_on(void);
extern uint32_t kmalloc_fail;           /* one kmalloc in so many finds no memory (0: none by design); a test's: /proc/sys/debug/probe */

#endif

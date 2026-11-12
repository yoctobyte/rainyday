/* Gibux: kernel heap. Small blocks from per-size free lists, large ones from
   the vmalloc area (virtually contiguous, physically scattered pages). */
#ifndef GIBUX_KMALLOC_H
#define GIBUX_KMALLOC_H

#include <stddef.h>

void *kmalloc(size_t n);
void *kzalloc(size_t n);
void kfree(void *p);
void *krealloc(void *p, size_t n);
char *kstrdup(const char *s);

#endif

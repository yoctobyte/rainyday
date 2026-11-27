/* KMSAN (the kernel memory sanitiser): none in a process */
#ifndef _RD_KMSAN_H
#define _RD_KMSAN_H
#define kmsan_handle_dma(page, offset, size, dir) do { } while (0)
#endif

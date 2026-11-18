/* Rainyday: the user window, where an arch has one (ARCH_USER_WINDOW: the
   ESP32-S3's cache MMU; arch/xtensa/window.c) */
#ifndef RAINYDAY_WINDOW_H
#define RAINYDAY_WINDOW_H
#include <stdint.h>

struct window;
struct window *window_new(void);
int window_index(uint32_t va);
int window_map_kernel_page(struct window *w, int i, uint32_t kva);
uint32_t window_map_new_page(struct window *w, int i);
void window_switch(struct window *w);
void window_free(struct window *w);

#endif

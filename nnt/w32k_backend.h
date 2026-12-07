/* NNT's win32k (ticket 0084, M4): the display backends' interface. NNT
   keeps every window's pixels itself (nt_gdi.c: one surface per top-level
   window); a backend only shows them: one backend window per top-level
   window (WS_POPUPs included: menus, tooltips), children drawn into their
   top-level's surface. Backends: "dump" (nt_display.c: each window's
   pixels as a PPM file, for tests), X11 and Wayland (later in M4), DRM
   (optional). Chosen by $NNT_DISPLAY: "name" or "name:argument".

   What comes back (input, configure, close, focus, screens): later, with
   input; through display_* calls into NNT. */
#pragma once
#include <stdint.h>

enum { BK_TOPLEVEL, BK_POPUP };                 /* a window's kind */
#define BK_CAN_POSITION 1u                      /* the backend places windows where win32k says (X11: yes; Wayland: no) */

struct bk_window;                               /* the backend's own */

struct backend {
    const char *name;
    unsigned caps;
    int (*init)(const char *arg);               /* 0: ready */
    struct bk_window *(*create)(uint64_t hwnd, int kind, struct bk_window *owner, int32_t x, int32_t y,
                                int32_t w, int32_t h);
    void (*destroy)(struct bk_window *);
    void (*configure)(struct bk_window *, int32_t x, int32_t y, int32_t w, int32_t h);
    void (*show)(struct bk_window *, int shown);
    void (*title)(struct bk_window *, const char *utf8);
    /* the window's pixels (0x00RRGGBB, w x h), damage: l t r b, the part that changed */
    void (*present)(struct bk_window *, const uint32_t *px, int32_t w, int32_t h, const int32_t damage[4]);
};

/* nt_display.c: what nt_win.c and nt_gdi.c tell it */
void display_init(void);
void display_shown(uint32_t top, int shown);    /* a top-level window shown, hidden */
void display_moved(uint32_t top);               /* its rectangle changed */
void display_titled(uint32_t top);
void display_gone(uint32_t top);
void display_damage(uint32_t top, const int32_t r[4]);  /* its pixels changed (surface coordinates) */
void display_flush(void);                       /* what changed: presented */

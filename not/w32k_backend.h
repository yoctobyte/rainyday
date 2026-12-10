/* NOT's win32k (ticket 0084, M4): the display backends' interface. NOT
   keeps every window's pixels itself (nt_gdi.c: one surface per top-level
   window); a backend only shows them: one backend window per top-level
   window (WS_POPUPs included: menus, tooltips), children drawn into their
   top-level's surface. Backends: helper processes (nt_display.c's
   "remote", backend_proto.h): not-x11, not-ppm (each window as a PPM
   file, for tests), Wayland next, DRM optional. Chosen by $NOT_DISPLAY:
   "name" or "name:argument".

   What comes back (input, configure, close, focus, screens): later, with
   input; through display_* calls into NOT. */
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
    /* the window's pixels (0x00RRGGBB, w x h, stride w * 4): px in NOT, fd its shared memory; until the next */
    void (*buffer)(struct bk_window *, const uint32_t *px, int fd, int32_t w, int32_t h);
    /* damage: l t r b, the part of the buffer that changed */
    void (*present)(struct bk_window *, const int32_t damage[4]);
    void (*state)(struct bk_window *, int state);   /* BK_STATE_* (backend_proto.h) */
    void (*above)(struct bk_window *, int on);
    void (*warp)(int32_t x, int32_t y);
    void (*activate)(struct bk_window *);
    void (*cursor)(struct bk_window *, const char *name);   /* the host's cursor of that name, over it */
    void (*shape)(struct bk_window *, const int32_t (*r)[4], int n);    /* SetWindowRgn's (window coordinates;
                                                                           n < 0: none) */
    void (*movesize)(struct bk_window *, int edges);    /* the host moves (0) or sizes it, from the press */
};

/* nt_display.c: what nt_win.c and nt_gdi.c tell it */
void display_init(void);
void display_shown(uint32_t top, int shown);    /* a top-level window shown, hidden */
void display_moved(uint32_t top);               /* its rectangle changed */
void display_titled(uint32_t top);
void display_state(uint32_t top, int state);   /* minimized (1), maximized (2), neither (0) */
void display_above(uint32_t top, int on);       /* WS_EX_TOPMOST */
void display_warp(int32_t x, int32_t y);        /* SetCursorPos */
void display_activate(uint32_t top);            /* asked of the host */
void display_cursor(const char *name);          /* the cursor (X's cursor font names: left_ptr, xterm...) */
void display_pointer_in(uint32_t top);          /* the pointer is over it (the cursor shown there)  */
void display_gone(uint32_t top);
int display_movesize(uint32_t top, int hit);    /* a caption or border pressed: 1 when the host moves or sizes
                                                   it (no BK_CAN_POSITION), NOT's loop not run */
void display_shape(uint32_t top);               /* its window region changed (win_shape: what it is) */
int win_shape(uint32_t top, const int32_t (**r)[4]);   /* nt_win.c: its region's rectangles, window coordinates
                                                           (-1: none) */
void display_damage(uint32_t top, const int32_t r[4]);  /* its pixels changed (surface coordinates) */
void display_flush(void);                       /* what changed: presented */
int display_fd(void);                           /* the helper's socket (-1: none): its input there */
void display_input(void);                       /* its next message read, acted on */
/* input (nt_win.c), from the display helper: hwnd its top-level window */
void win_pointer(uint64_t hwnd, int kind, int button, const int32_t a[4], uint32_t when);   /* (when: the helper's ms, 0 none) */
void win_key(uint64_t hwnd, int down, uint32_t vk, uint32_t scan, uint32_t ch);
void win_close(uint64_t hwnd);
void win_state(uint64_t hwnd, int state);
void win_workarea(const int32_t r[4]);
void win_layout(int group, const char *body, uint32_t len);   /* BKM_LAYOUT: the host's keyboard layouts */
void win_keymap(const uint8_t *body, uint32_t len);           /* BKM_KEYMAP: its typing keys */
uint64_t wnd_top_hwnd(uint64_t hwnd);           /* a window's top-level window (0: no such window) */
/* the host's file chooser (backend_proto.h's BKM_FILEDIALOG): asked of the helper (-1: no helper); its answer
   comes to host_answer (nt_host.c) */
int display_file_dialog(uint64_t cookie, uint64_t owner, int save, uint32_t flags, uint32_t index,
                        const char *body, uint32_t len);
void display_clip_offer(const char *utf8, size_t n);   /* the clipboard's text to the host's (utf8 0: none) */
void win_clip_host(const char *utf8, size_t n); /* the host's clipboard's text came (nt_win.c) */
void display_clip_image(const uint8_t *png, size_t n, int add);     /* its image (add: with the text just sent) */
void win_clip_host_image(const uint8_t *png, size_t n, int add);    /* the host's image came */
void win_focus(uint64_t hwnd, int on);          /* the host's focus came (1) or went (0) */
void win_host_pos(uint64_t hwnd, const int32_t a[4]);   /* the host moved or sized it: x y w h */         /* l t r b; 0 0 0 0: the whole screen */

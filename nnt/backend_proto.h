/* NNT's win32k (ticket 0084, M4): NNT <-> an out-of-process display backend
   (nnt-x11, later nnt-wayland). Owner 12-07: backends are helper processes,
   linked against their own libraries (libxcb, libwayland-client), so NNT
   stays static, small, and apart from them (isolation, licences).

   NNT starts the helper ($NNT_LIBEXEC, default /usr/lib/nnt, /nnt-NAME
   ARG) with one end of a socketpair (SOCK_STREAM) as fd 3. Each message:
   the header below, then len bytes (a title: UTF-8). A
   window's pixels are shared, never sent: BUFFER carries the memory's fd
   (SCM_RIGHTS), w x h pixels of 32 bits, 0x00RRGGBB, stride w * 4; PRESENT
   only says which part changed. Windows are named by NNT's id (its HWND).

   Helper -> NNT: SYNC's answer (all before it is on the screen); input
   (pointer, keys), close; later configure, focus. */
#pragma once
#include <stdint.h>

enum {
    BKM_HELLO = 1,          /* helper -> NNT, first: a[0] its capabilities (BK_CAN_POSITION...) */
    BKM_CREATE,             /* id, owner (0: none), a: x y w h, kind (BK_TOPLEVEL, BK_POPUP) */
    BKM_DESTROY,            /* id */
    BKM_CONFIGURE,          /* both ways: id, a: x y w h (helper -> NNT: the host's window manager moved or sized it) */
    BKM_SHOW,               /* id, kind: shown (1) or hidden (0) */
    BKM_TITLE,              /* id, then len bytes of UTF-8 */
    BKM_BUFFER,             /* id, a: 0 0 w h; its fd attached */
    BKM_PRESENT,            /* id, a: l t r b (pixels of the buffer that changed) */
    BKM_SYNC,               /* id: a cookie; answered with BKM_SYNC and the same id once all before it is done */
    /* helper -> NNT: input (id: the window it happened in) */
    BKM_POINTER,            /* kind: BK_PTR_*, owner: the button (1 left, 2 right, 3 middle; 0 a move;
                               the wheels: the turn, signed, 120 a notch, up and right positive),
                               a: x y in the window (its top left 0 0), x y on the screen */
    BKM_KEY,                /* kind: 1 down, 0 up; a: Windows' virtual-key code, the scan code (0x100: extended),
                               the character it types (UTF-32, shift and the layout applied; 0: none) */
    BKM_CLOSE,              /* the user asked the window to close (a window manager's close) */
    BKM_STATE,              /* both ways: kind BK_STATE_* (NNT -> helper: what win32k made it;
                               helper -> NNT: what the user made it with the host's window manager) */
    BKM_ABOVE,              /* NNT -> helper: kind 1: kept above others (WS_EX_TOPMOST), 0: not */
    BKM_WARP,               /* NNT -> helper: the pointer moved there (SetCursorPos), a: x y on the screen */
    BKM_WORKAREA,           /* helper -> NNT: the screen less the host's panels, a: l t r b (EWMH's _NET_WORKAREA) */
    BKM_CURSOR,             /* NNT -> helper: the cursor over the window: len bytes, its name (X's cursor font's:
                               left_ptr, xterm, watch, crosshair, sb_h_double_arrow, hand2...) */
    BKM_FOCUS,              /* both ways: kind 1 (NNT -> helper: activated, asked of the manager; helper -> NNT:
                               the host's focus came to it), 0 (helper -> NNT: went to no NNT window) */
};
enum { BK_STATE_NORMAL = 0, BK_STATE_MINIMIZED = 1, BK_STATE_MAXIMIZED = 2 };
enum { BK_PTR_MOVE = 0, BK_PTR_DOWN = 1, BK_PTR_UP = 2, BK_PTR_WHEEL = 3, BK_PTR_HWHEEL = 4 };

struct bkmsg {
    uint32_t type, len;     /* len: bytes after the header */
    uint64_t id, owner;
    int32_t a[4];
    int32_t kind, pad;
};

#define BKM_MAX 4096        /* the largest message, header included */

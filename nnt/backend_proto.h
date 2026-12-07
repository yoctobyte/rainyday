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

   Helper -> NNT: SYNC's answer (all before it is on the screen); later
   input, configure, close, focus. */
#pragma once
#include <stdint.h>

enum {
    BKM_HELLO = 1,          /* helper -> NNT, first: a[0] its capabilities (BK_CAN_POSITION...) */
    BKM_CREATE,             /* id, owner (0: none), a: x y w h, kind (BK_TOPLEVEL, BK_POPUP) */
    BKM_DESTROY,            /* id */
    BKM_CONFIGURE,          /* id, a: x y w h */
    BKM_SHOW,               /* id, kind: shown (1) or hidden (0) */
    BKM_TITLE,              /* id, then len bytes of UTF-8 */
    BKM_BUFFER,             /* id, a: 0 0 w h; its fd attached */
    BKM_PRESENT,            /* id, a: l t r b (pixels of the buffer that changed) */
    BKM_SYNC,               /* id: a cookie; answered with BKM_SYNC and the same id once all before it is done */
};

struct bkmsg {
    uint32_t type, len;     /* len: bytes after the header */
    uint64_t id, owner;
    int32_t a[4];
    int32_t kind, pad;
};

#define BKM_MAX 4096        /* the largest message, header included */

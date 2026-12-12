/* NOT's win32k (ticket 0084, M4): NOT <-> an out-of-process display backend
   (not-x11, later not-wayland). Owner 12-07: backends are helper processes,
   linked against their own libraries (libxcb, libwayland-client), so NOT
   stays static, small, and apart from them (isolation, licences).

   NOT starts the helper ($NOT_LIBEXEC, default /usr/lib/not, /not-NAME
   ARG) with one end of a socketpair (SOCK_STREAM) as fd 3. Each message:
   the header below, then len bytes (a title: UTF-8). A
   window's pixels are shared, never sent: BUFFER carries the memory's fd
   (SCM_RIGHTS), w x h pixels of 32 bits, 0x00RRGGBB, stride w * 4; PRESENT
   only says which part changed. Windows are named by NOT's id (its HWND).

   Helper -> NOT: SYNC's answer (all before it is on the screen); input
   (pointer, keys), close; later configure, focus. */
#pragma once
#include <stdint.h>

enum {
    BKM_HELLO = 1,          /* helper -> NOT, first: a[0] its capabilities (BK_CAN_POSITION...) */
    BKM_CREATE,             /* id, owner (0: none), a: x y w h, kind (BK_TOPLEVEL, BK_POPUP) */
    BKM_DESTROY,            /* id */
    BKM_CONFIGURE,          /* both ways: id, a: x y w h (helper -> NOT: the host's window manager moved or sized it) */
    BKM_SHOW,               /* id, kind: shown (1) or hidden (0) */
    BKM_TITLE,              /* id, then len bytes of UTF-8 */
    BKM_BUFFER,             /* id, a: 0 0 w h; its fd attached */
    BKM_PRESENT,            /* id, a: l t r b (pixels of the buffer that changed) */
    BKM_SYNC,               /* id: a cookie; answered with BKM_SYNC and the same id once all before it is done */
    /* helper -> NOT: input (id: the window it happened in) */
    BKM_POINTER,            /* kind: BK_PTR_*, owner: the button (1 left, 2 right, 3 middle; 0 a move;
                               the wheels: the turn, signed, 120 a notch, up and right positive),
                               a: x y in the window (its top left 0 0), x y on the screen */
    BKM_KEY,                /* kind: 1 down, 0 up; a: Windows' virtual-key code, the scan code (0x100: extended),
                               the character it types (UTF-32, shift and the layout applied; 0: none) */
    BKM_CLOSE,              /* the user asked the window to close (a window manager's close) */
    BKM_STATE,              /* both ways: kind BK_STATE_* (NOT -> helper: what win32k made it;
                               helper -> NOT: what the user made it with the host's window manager) */
    BKM_ABOVE,              /* NOT -> helper: kind 1: kept above others (WS_EX_TOPMOST), 0: not */
    BKM_WARP,               /* NOT -> helper: the pointer moved there (SetCursorPos), a: x y on the screen */
    BKM_WORKAREA,           /* helper -> NOT: the screen less the host's panels, a: l t r b (EWMH's _NET_WORKAREA) */
    BKM_CURSOR,             /* NOT -> helper: the cursor over the window: len bytes, its name (X's cursor font's:
                               left_ptr, xterm, watch, crosshair, sb_h_double_arrow, hand2...) */
    BKM_FOCUS,              /* both ways: kind 1 (NOT -> helper: activated, asked of the manager; helper -> NOT:
                               the host's focus came to it), 0 (helper -> NOT: went to no NOT window) */
    BKM_FILEDIALOG,         /* NOT -> helper: the host's file chooser, for comdlg32 (nt_host.c): id a cookie, owner
                               the window it belongs to (0: none), kind 0 open, 1 save, 2 a folder (0122), a: flags (1 several files,
                               2 they must exist, 4 ask before overwriting), the filter shown first (1..); body,
                               UTF-8, each ending in 0: the title, the directory (Linux; empty: the helper's
                               choice), the name proposed, then the filter's pairs (a name, its patterns,
                               ";"-separated, Windows' "*.txt;*.log")
                               helper -> NOT: the same cookie; kind 0 chosen, 1 cancelled, 2 no chooser on the
                               host (comdlg32's own dialog then); a[0] the filter chosen (0: not known); body
                               the paths chosen (Linux, absolute), each ending in 0. Kind 3 a colour (ChooseColor:
                               the body its title and the colour first shown, "#rrggbb"; answered by the colour)
                               and 4 a message box (MessageBox: its caption and text, a[0] its MB_ style;
                               answered by a[0], the button's ID): not/hostdlg.h (0122) */
    BKM_SHAPE,              /* NOT -> helper: the window's shape (SetWindowRgn): len bytes of int32 l t r b
                               rectangles in the window (its top left 0 0); len 0: none, all of it */
    BKM_MOVESIZE,           /* NOT -> helper, to one without BK_CAN_POSITION (Wayland): a caption (kind 0) or a
                               border (kind: the edges, xdg_toplevel's: 1 top, 2 bottom, 4 left, 8 right, or'd)
                               pressed: the host's interactive move or resize, from the press it last told */
    BKM_CLIP,               /* both ways, the clipboard's text: kind 1, a memfd attached holding a[0] bytes of UTF-8
                               (lines ending in \n; NOT -> helper: a Windows program set it, the host's clipboard
                               offers it now; helper -> NOT: the host's clipboard changed to it); kind 2: its image,
                               a PNG of a[0] bytes in the memfd (image/png), a[1] 1: offered with the text just sent
                               (else instead of any); kind 0 (NOT -> helper): nothing there any more (the host's
                               clipboard not offered by us) */
    BKM_LAYOUT,             /* helper -> NOT: the host's keyboard layouts, at start and when they change: kind the
                               active one (XKB's group, 0..3); body: XKB's layout names, ","-separated, a "\n",
                               their variants likewise ("us,de\n,nodeadkeys"). NOT answers GetKeyboardLayout with
                               the HKL of it and tells the windows (WM_INPUTLANGCHANGE): the host switches */
    BKM_KEYMAP,             /* helper -> NOT: the active layout's typing keys, after each BKM_LAYOUT: body 20 bytes
                               a key: scan code (set 1), VK, 2 spare, then the characters (uint32 each, 0: none) at
                               its levels: none, Shift, AltGr, Shift+AltGr. NOT answers ToUnicode, VkKeyScan,
                               MapVirtualKey from it (US English's for keys not in it) */
    BKM_SETTINGS,           /* helper -> NOT: the host desktop's look, at start and when it changes: body lines
                               "key=value": scheme=light|dark, accent=RRGGBB, dpi=N (a key not told keeps its value;
                               nt_hostset.c) */
};
enum { BK_STATE_NORMAL = 0, BK_STATE_MINIMIZED = 1, BK_STATE_MAXIMIZED = 2 };
enum { BK_PTR_MOVE = 0, BK_PTR_DOWN = 1, BK_PTR_UP = 2, BK_PTR_WHEEL = 3, BK_PTR_HWHEEL = 4 };

struct bkmsg {
    uint32_t type, len;     /* len: bytes after the header */
    uint64_t id, owner;
    int32_t a[4];
    int32_t kind, pad;      /* pad: BKM_POINTER's time, the helper's CLOCK_MONOTONIC milliseconds (0: not told):
                               a double click told by when it happened, not by when NOT got to it */
};

#define BKM_MAX 4096        /* the largest message, header included */

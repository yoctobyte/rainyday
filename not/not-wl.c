/* not-wl: NOT's Wayland display backend (ticket 0084, M4), a helper process NOT starts (backend_proto.h: its
   socket is fd 3; argv[1] the Wayland display's name, empty: $WAYLAND_DISPLAY, else wayland-0). It speaks the
   Wayland wire protocol itself (no libwayland: static, as NOT's other helpers, nothing to match on the host).

   Each NOT top-level window is an xdg_toplevel (floating, any compositor; NOT draws its own frame, so the
   decorations are the client's, xdg-decoration's default); popups (menus, tooltips, list drop-downs) are
   subsurfaces of the window that owns them, placed where win32k says relative to it (Wayland gives a client
   no positions on the screen; a popup with no owner is a toplevel of its own). Pixels are NOT's shared memory
   (BKM_BUFFER's fd) as a wl_shm pool, XRGB8888 (0x00RRGGBB, stride w * 4): attached and committed on
   BKM_PRESENT, no copy here.

   Input: wl_pointer (surface-local points; the screen's as NOT places the window: a toplevel's place is not
   known to a Wayland client), wl_keyboard (evdev codes to Windows' virtual keys and scan codes; the characters
   from the US layout: the compositor's keymap not read yet). The host's focus (xdg_toplevel's "activated")
   told as BKM_FOCUS; its maximize and close as BKM_STATE and BKM_CLOSE; a size it asks for as BKM_CONFIGURE.
   Cursors by name through cursor-shape-v1 where the compositor has it. BKM_MOVESIZE (a caption or a border
   pressed, NOT's move/size loop not run: BK_CAN_POSITION not told) starts the compositor's interactive move or
   resize. The work area: the first output's size. Not here: SetCursorPos (BKM_WARP), window shapes, keeping
   a window above (Wayland's clients cannot), the host's file chooser (comdlg32's own dialog then).
     cc -O2 -static -o not-wl not-wl.c */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "backend_proto.h"

enum { BK_TOPLEVEL, BK_POPUP };

static int sock = 3;                    /* NOT */
static int greeted;                     /* HELLO sent: NOT takes the rest (nothing before it) */
static int wl = -1;                     /* the compositor */

static void tell(uint32_t type, uint64_t id, uint64_t owner, int32_t a0, int32_t a1, int32_t a2, int32_t a3,
                 int32_t kind)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int32_t ms = (int32_t)((uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000) | 1);
    struct bkmsg m = { type, 0, id, owner, { a0, a1, a2, a3 }, kind, type == BKM_POINTER ? ms : 0 };
    if (!greeted && type != BKM_HELLO)
        return;
    greeted = 1;
    if (send(sock, &m, sizeof m, MSG_NOSIGNAL) != (ssize_t)sizeof m)
        exit(0);
}

/* ---- the wire: requests out (with fds), events in ---- */

static uint8_t out[65536];
static size_t outn;
static int outfd[28], noutfd;
static uint32_t next_id = 2;            /* (1: wl_display) */

static void flush_out(void)
{
    size_t at = 0;
    while (at < outn) {
        struct iovec v = { out + at, outn - at };
        char cb[CMSG_SPACE(sizeof outfd)];
        struct msghdr mh = { .msg_iov = &v, .msg_iovlen = 1 };
        if (noutfd) {
            mh.msg_control = cb;
            mh.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)noutfd);
            struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
            c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)noutfd);
            memcpy(CMSG_DATA(c), outfd, sizeof(int) * (size_t)noutfd);
        }
        ssize_t r = sendmsg(wl, &mh, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            fprintf(stderr, "not-wl: the compositor went away\n");
            exit(0);
        }
        noutfd = 0;
        at += (size_t)r;
    }
    outn = 0;
}

/* one request: obj, opcode, then the arguments as format letters: u/i (32 bits), f (fixed, given as int),
   o (an object id, 0 none), n (a new id: the number given), s (a string, 0: null), h (an fd) */
static void req(uint32_t obj, uint32_t op, const char *fmt, ...)
{
    uint8_t m[1024];
    size_t n = 8;
    va_list ap;
    va_start(ap, fmt);
    for (const char *f = fmt; *f; f++) {
        if (*f == 's') {
            const char *s = va_arg(ap, const char *);
            uint32_t l = s ? (uint32_t)strlen(s) + 1 : 0;
            if (n + 4 + l + 3 > sizeof m)
                l = 0;
            memcpy(m + n, &l, 4);
            n += 4;
            if (l) {
                memcpy(m + n, s, l);
                while (l & 3)
                    m[n + l++] = 0;
                n += l;
            }
        } else if (*f == 'h') {
            int fd = va_arg(ap, int);
            if (noutfd < (int)(sizeof outfd / sizeof outfd[0]))
                outfd[noutfd++] = fd;
        } else {
            uint32_t v = va_arg(ap, uint32_t);
            memcpy(m + n, &v, 4);
            n += 4;
        }
    }
    va_end(ap);
    uint32_t h[2] = { obj, (uint32_t)n << 16 | op };
    memcpy(m, h, 8);
    if (outn + n > sizeof out || noutfd > 20)
        flush_out();
    memcpy(out + outn, m, n);
    outn += n;
}

static uint32_t new_id(void)
{
    return next_id++;
}

/* ---- the globals ---- */

static uint32_t registry, compositor, subcompositor, shm, wm_base, seat, output, cursor_mgr;
static uint32_t pointer, keyboard, cursor_dev;
static uint32_t ptr_serial, key_serial, enter_serial, last_serial;
static int32_t out_w, out_h;

/* ---- windows ---- */

#define NWIN 256
static struct win {
    uint64_t id, owner;
    int used, popup, shown, configured, want_present, maximized, minimized, activated;
    int32_t x, y, w, h;                 /* NOT's: its place on its screen, its size */
    uint32_t surface, xdg_surface, toplevel, subsurface;
    uint32_t pool, buffer;
    int32_t bw, bh;                     /* the buffer's size */
    int32_t dmg[4];                     /* what changed since the last commit (l t r b; l >= r none) */
    char title[256];
    char cursor[48];
} win[NWIN];

static struct win *win_of(uint64_t id)
{
    for (int i = 0; i < NWIN; i++)
        if (win[i].used && win[i].id == id)
            return &win[i];
    return 0;
}

static struct win *win_of_surface(uint32_t s)
{
    for (int i = 0; i < NWIN; i++)
        if (win[i].used && win[i].surface == s && s)
            return &win[i];
    return 0;
}

static struct win *win_of_toplevel(uint32_t t)
{
    for (int i = 0; i < NWIN; i++)
        if (win[i].used && (win[i].toplevel == t || win[i].xdg_surface == t) && t)
            return &win[i];
    return 0;
}

/* the window a popup sits on: its owner's surface (shown), else none */
static struct win *host_of(struct win *w)
{
    struct win *o = w->owner ? win_of(w->owner) : 0;
    return o && o->shown && o->surface ? o : 0;
}

static void commit_pixels(struct win *w)
{
    if (!w->surface || !w->buffer || (w->toplevel && !w->configured))
        return;
    req(w->surface, 1, "oii", w->buffer, 0, 0);                         /* attach */
    if (w->dmg[0] < w->dmg[2] && w->dmg[1] < w->dmg[3])
        req(w->surface, 9, "iiii", w->dmg[0], w->dmg[1], w->dmg[2] - w->dmg[0], w->dmg[3] - w->dmg[1]);
    else
        req(w->surface, 9, "iiii", 0, 0, w->bw, w->bh);                   /* damage_buffer: all */
    req(w->surface, 6, "");                                             /* commit */
    w->dmg[0] = w->dmg[1] = 0, w->dmg[2] = w->dmg[3] = 0;
    w->want_present = 0;
}

static void map_window(struct win *w)
{
    if (w->surface)
        return;
    w->surface = new_id();
    req(compositor, 0, "n", w->surface);                                /* create_surface */
    struct win *h = w->popup ? host_of(w) : 0;
    if (h && subcompositor) {           /* (a popup: on its owner, where win32k put it relative to it) */
        w->subsurface = new_id();
        req(subcompositor, 1, "noo", w->subsurface, w->surface, h->surface);   /* get_subsurface */
        req(w->subsurface, 1, "ii", w->x - h->x, w->y - h->y);          /* set_position */
        req(w->subsurface, 5, "");                                      /* set_desync */
        req(w->subsurface, 2, "o", h->surface);                         /* place_above */
        req(h->surface, 6, "");                                         /* (the parent's commit applies them) */
        w->configured = 1;
        commit_pixels(w);
        return;
    }
    w->xdg_surface = new_id();
    req(wm_base, 2, "no", w->xdg_surface, w->surface);                  /* get_xdg_surface */
    w->toplevel = new_id();
    req(w->xdg_surface, 1, "n", w->toplevel);                           /* get_toplevel */
    struct win *o = w->owner ? win_of(w->owner) : 0;
    if (o && o->toplevel)
        req(w->toplevel, 1, "o", o->toplevel);                          /* set_parent: a dialog's owner */
    req(w->toplevel, 3, "s", "not");                                    /* set_app_id */
    if (w->title[0])
        req(w->toplevel, 2, "s", w->title);
    if (w->maximized)
        req(w->toplevel, 9, "");
    req(w->surface, 6, "");             /* (the first commit, no buffer: the compositor configures it) */
    w->configured = 0;
}

static void unmap_window(struct win *w)
{
    for (int i = 0; i < NWIN; i++)      /* (its popups go with it: their parent surface) */
        if (win[i].used && win[i].owner == w->id && win[i].subsurface)
            unmap_window(&win[i]);
    if (w->subsurface)
        req(w->subsurface, 0, "");
    if (w->toplevel)
        req(w->toplevel, 0, "");
    if (w->xdg_surface)
        req(w->xdg_surface, 0, "");
    if (w->surface)
        req(w->surface, 0, "");
    w->subsurface = w->toplevel = w->xdg_surface = w->surface = 0;
    w->configured = 0;
}

static void drop_buffer(struct win *w)
{
    if (w->buffer)
        req(w->buffer, 0, "");                                          /* wl_buffer.destroy */
    if (w->pool)
        req(w->pool, 1, "");                                            /* wl_shm_pool.destroy */
    w->buffer = w->pool = 0;
}

/* ---- cursors: X's cursor font names (BKM_CURSOR) as cursor-shape-v1's shapes ---- */

static uint32_t shape_of(const char *n)
{
    static const struct { const char *name; uint32_t shape; } t[] = {
        { "left_ptr", 1 }, { "xterm", 9 }, { "watch", 6 }, { "crosshair", 8 }, { "hand2", 4 }, { "hand1", 4 },
        { "question_arrow", 3 }, { "fleur", 13 }, { "sb_h_double_arrow", 26 }, { "sb_v_double_arrow", 27 },
        { "top_left_corner", 29 }, { "bottom_right_corner", 29 }, { "top_right_corner", 28 },
        { "bottom_left_corner", 28 }, { "circle", 15 }, { "X_cursor", 15 }, { "sb_up_arrow", 19 },
        { "left_side", 25 }, { "right_side", 18 }, { "top_side", 19 }, { "bottom_side", 22 } };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(n, t[i].name))
            return t[i].shape;
    return 1;
}

static struct win *ptr_win;             /* the window the pointer is in */
static int32_t ptr_x, ptr_y;            /* there */

static void cursor_show(void)
{
    if (cursor_dev && ptr_win && enter_serial)
        req(cursor_dev, 1, "uu", enter_serial, shape_of(ptr_win->cursor[0] ? ptr_win->cursor : "left_ptr"));
}

/* ---- keys: evdev's codes as Windows' virtual keys (scan codes: evdev's, 0x100 the extended ones) and the
   US layout's characters ---- */

static const uint8_t vk_tab[128] = {
    [1] = 0x1B, [2] = '1', [3] = '2', [4] = '3', [5] = '4', [6] = '5', [7] = '6', [8] = '7', [9] = '8', [10] = '9',
    [11] = '0', [12] = 0xBD, [13] = 0xBB, [14] = 0x08, [15] = 0x09, [16] = 'Q', [17] = 'W', [18] = 'E', [19] = 'R',
    [20] = 'T', [21] = 'Y', [22] = 'U', [23] = 'I', [24] = 'O', [25] = 'P', [26] = 0xDB, [27] = 0xDD, [28] = 0x0D,
    [29] = 0x11, [30] = 'A', [31] = 'S', [32] = 'D', [33] = 'F', [34] = 'G', [35] = 'H', [36] = 'J', [37] = 'K',
    [38] = 'L', [39] = 0xBA, [40] = 0xDE, [41] = 0xC0, [42] = 0x10, [43] = 0xDC, [44] = 'Z', [45] = 'X', [46] = 'C',
    [47] = 'V', [48] = 'B', [49] = 'N', [50] = 'M', [51] = 0xBC, [52] = 0xBE, [53] = 0xBF, [54] = 0x10, [55] = 0x6A,
    [56] = 0x12, [57] = 0x20, [58] = 0x14, [59] = 0x70, [60] = 0x71, [61] = 0x72, [62] = 0x73, [63] = 0x74,
    [64] = 0x75, [65] = 0x76, [66] = 0x77, [67] = 0x78, [68] = 0x79, [69] = 0x90, [70] = 0x91, [71] = 0x67,
    [72] = 0x68, [73] = 0x69, [74] = 0x6D, [75] = 0x64, [76] = 0x65, [77] = 0x66, [78] = 0x6B, [79] = 0x61,
    [80] = 0x62, [81] = 0x63, [82] = 0x60, [83] = 0x6E, [87] = 0x7A, [88] = 0x7B, [96] = 0x0D, [97] = 0x11,
    [98] = 0x6F, [99] = 0x2C, [100] = 0x12, [102] = 0x24, [103] = 0x26, [104] = 0x21, [105] = 0x25, [106] = 0x27,
    [107] = 0x23, [108] = 0x28, [109] = 0x22, [110] = 0x2D, [111] = 0x2E, [119] = 0x13, [125] = 0x5B, [126] = 0x5C,
    [127] = 0x5D };
static const uint8_t ext_scan[128] = {          /* (the extended ones: their set-1 code) */
    [96] = 0x1C, [97] = 0x1D, [98] = 0x35, [99] = 0x37, [100] = 0x38, [102] = 0x47, [103] = 0x48, [104] = 0x49,
    [105] = 0x4B, [106] = 0x4D, [107] = 0x4F, [108] = 0x50, [109] = 0x51, [110] = 0x52, [111] = 0x53,
    [125] = 0x5B, [126] = 0x5C, [127] = 0x5D };
static const char us_lo[] = "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
static const char us_hi[] = "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
static uint32_t mods;                   /* depressed | latched; locked apart */
static uint32_t locked;

static uint32_t char_of(uint32_t key)
{
    int shift = (mods & 1) != 0, caps = (locked & 2) != 0, ctrl = (mods & 4) != 0;
    if (key >= 71 && key <= 83 && (locked & 0x10)) {                    /* (the keypad, Num Lock on) */
        static const char kp[] = "789-456+1230.";
        return (uint8_t)kp[key - 71];
    }
    if (key == 96)
        return '\r';
    if (key == 98)
        return '/';
    if (key >= sizeof us_lo - 1)
        return 0;
    uint32_t c = (uint8_t)(shift ? us_hi : us_lo)[key];
    if (caps && c >= 'a' && c <= 'z')
        c -= 32;
    else if (caps && c >= 'A' && c <= 'Z')
        c += 32;
    if (ctrl && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
        c &= 0x1F;                      /* (Ctrl+letter: its control character, as Windows' TranslateMessage) */
    return c;
}

/* ---- events in ---- */

static uint8_t in[65536];
static size_t inn;

static int32_t ival(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v; }
static uint32_t uval(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static void global(uint32_t name, const char *iface, uint32_t ver)
{
#define BIND(var, want) do { var = new_id(); req(registry, 0, "usun", name, iface, ver < (want) ? ver : (want), var); } while (0)
    if (!strcmp(iface, "wl_compositor") && !compositor)
        BIND(compositor, 4);
    else if (!strcmp(iface, "wl_subcompositor") && !subcompositor)
        BIND(subcompositor, 1);
    else if (!strcmp(iface, "wl_shm") && !shm)
        BIND(shm, 1);
    else if (!strcmp(iface, "xdg_wm_base") && !wm_base)
        BIND(wm_base, 2);
    else if (!strcmp(iface, "wl_seat") && !seat)
        BIND(seat, 5);
    else if (!strcmp(iface, "wl_output") && !output)
        BIND(output, 2);
    else if (!strcmp(iface, "wp_cursor_shape_manager_v1") && !cursor_mgr)
        BIND(cursor_mgr, 1);
#undef BIND
}

static int32_t pending_w, pending_h, pending_max, pending_act;
static uint32_t sync_cb[64];
static uint64_t sync_cookie[64];
static uint32_t roundtrip_cb;
static int roundtrip_done;

static void focus_update(void)
{
    static uint64_t told;
    uint64_t now = 0;
    for (int i = 0; i < NWIN; i++)
        if (win[i].used && win[i].activated)
            now = win[i].id;
    if (now != told) {
        if (now)
            tell(BKM_FOCUS, now, 0, 0, 0, 0, 0, 1);
        else if (told)
            tell(BKM_FOCUS, told, 0, 0, 0, 0, 0, 0);
        told = now;
    }
}

static void event(uint32_t obj, uint32_t op, const uint8_t *a, size_t n, int fd)
{
    (void)n;
    if (obj == 1) {
        if (op == 0) {
            const char *msg = (const char *)a + 12;
            fprintf(stderr, "not-wl: protocol error on %u: %u %s\n", uval(a), uval(a + 4), msg);
            exit(1);
        }
        return;                         /* (delete_id) */
    }
    if (obj == registry && op == 0) {
        global(uval(a), (const char *)a + 8, uval(a + 4 + ((uval(a + 4) + 3) & ~3u) + 4));
        return;
    }
    if (obj == roundtrip_cb && op == 0) {
        roundtrip_done = 1;
        return;
    }
    for (int i = 0; i < 64; i++)
        if (sync_cb[i] && obj == sync_cb[i] && op == 0) {
            tell(BKM_SYNC, sync_cookie[i], 0, 0, 0, 0, 0, 0);
            sync_cb[i] = 0;
            return;
        }
    if (obj == wm_base && op == 0) {    /* ping */
        req(wm_base, 3, "u", uval(a));
        return;
    }
    if (obj == output) {
        if (op == 1 && (uval(a) & 1)) { /* the current mode: the work area */
            out_w = ival(a + 4), out_h = ival(a + 8);
            tell(BKM_WORKAREA, 0, 0, 0, 0, out_w, out_h, 0);
        }
        return;
    }
    if (obj == seat && op == 0) {       /* capabilities */
        uint32_t caps = uval(a);
        if ((caps & 1) && !pointer) {
            pointer = new_id();
            req(seat, 0, "n", pointer);
            if (cursor_mgr) {
                cursor_dev = new_id();
                req(cursor_mgr, 1, "no", cursor_dev, pointer);
            }
        }
        if ((caps & 2) && !keyboard) {
            keyboard = new_id();
            req(seat, 1, "n", keyboard);
        }
        return;
    }
    struct win *w;
    if ((w = win_of_toplevel(obj))) {
        if (obj == w->xdg_surface && op == 0) {         /* configure: the toplevel's state applies */
            req(w->xdg_surface, 4, "u", uval(a));       /* ack_configure */
            w->configured = 1;
            if (pending_w > 0 && pending_h > 0 && (pending_w != w->w || pending_h != w->h))
                tell(BKM_CONFIGURE, w->id, 0, w->x, w->y, pending_w, pending_h, 0);
            if (pending_max != w->maximized) {
                w->maximized = pending_max;
                tell(BKM_STATE, w->id, 0, 0, 0, 0, 0, pending_max ? BK_STATE_MAXIMIZED : BK_STATE_NORMAL);
            }
            w->activated = pending_act;
            focus_update();
            commit_pixels(w);
            return;
        }
        if (obj == w->toplevel && op == 0) {            /* configure: size, states (applied with the next) */
            pending_w = ival(a), pending_h = ival(a + 4);
            uint32_t al = uval(a + 8);
            pending_max = pending_act = 0;
            for (uint32_t k = 0; k + 4 <= al; k += 4) {
                uint32_t s = uval(a + 12 + k);
                pending_max |= s == 1;
                pending_act |= s == 4;
            }
            return;
        }
        if (obj == w->toplevel && op == 1) {            /* close */
            tell(BKM_CLOSE, w->id, 0, 0, 0, 0, 0, 0);
            return;
        }
        return;
    }
    if (obj == pointer) {
        switch (op) {
        case 0:                                         /* enter */
            enter_serial = last_serial = uval(a);
            ptr_win = win_of_surface(uval(a + 4));
            ptr_x = ival(a + 8) / 256, ptr_y = ival(a + 12) / 256;
            cursor_show();
            if (ptr_win)
                tell(BKM_POINTER, ptr_win->id, 0, ptr_x, ptr_y, ptr_win->x + ptr_x, ptr_win->y + ptr_y, BK_PTR_MOVE);
            break;
        case 1:                                         /* leave */
            ptr_win = 0;
            break;
        case 2:                                         /* motion */
            ptr_x = ival(a + 4) / 256, ptr_y = ival(a + 8) / 256;
            if (ptr_win)
                tell(BKM_POINTER, ptr_win->id, 0, ptr_x, ptr_y, ptr_win->x + ptr_x, ptr_win->y + ptr_y, BK_PTR_MOVE);
            break;
        case 3: {                                       /* button: evdev's BTN_LEFT 0x110, RIGHT 0x111, MIDDLE 0x112 */
            ptr_serial = last_serial = uval(a);
            uint32_t b = uval(a + 8), st = uval(a + 12);
            int button = b == 0x110 ? 1 : b == 0x111 ? 2 : b == 0x112 ? 3 : 0;
            if (ptr_win && button)
                tell(BKM_POINTER, ptr_win->id, (uint64_t)button, ptr_x, ptr_y, ptr_win->x + ptr_x, ptr_win->y + ptr_y,
                     st ? BK_PTR_DOWN : BK_PTR_UP);
            break;
        }
        case 4: {                                       /* axis: 0 vertical, 1 horizontal; 10 a notch (fixed) */
            uint32_t ax = uval(a + 4);
            int32_t v = ival(a + 8);
            int32_t turn = v == 0 ? 0 : (int32_t)(-(int64_t)v * 120 / (10 * 256));
            if (ax == 1)
                turn = -turn;
            if (ptr_win && turn)
                tell(BKM_POINTER, ptr_win->id, (uint64_t)(int64_t)turn, ptr_x, ptr_y, ptr_win->x + ptr_x,
                     ptr_win->y + ptr_y, ax ? BK_PTR_HWHEEL : BK_PTR_WHEEL);
            break;
        }
        }
        return;
    }
    if (obj == keyboard) {
        static struct win *key_win;
        switch (op) {
        case 0:                                         /* keymap (not read: the US layout's characters) */
            break;
        case 1:                                         /* enter */
            key_win = win_of_surface(uval(a + 4));
            break;
        case 2:                                         /* leave */
            key_win = 0;
            break;
        case 3: {                                       /* key */
            key_serial = last_serial = uval(a);
            uint32_t key = uval(a + 8), down = uval(a + 12) != 0;
            uint32_t vk = key < 128 ? vk_tab[key] : 0;
            struct win *kw = key_win ? key_win : ptr_win;
            if (kw && vk) {
                int32_t scan = key < 128 && ext_scan[key] ? ext_scan[key] | 0x100 : (int32_t)key;
                tell(BKM_KEY, kw->id, 0, (int32_t)vk, scan, down ? (int32_t)char_of(key) : 0, 0, (int32_t)down);
            }
            break;
        }
        case 4:                                         /* modifiers: shift 1, lock 2, control 4, mod1 8, mod2 0x10 */
            mods = uval(a + 4) | uval(a + 8);
            locked = uval(a + 12);
            break;
        }
    }
    if (fd >= 0)
        close(fd);
}

/* the events there are (fds that came with them handed to the keymap's, the only one sent) */
static void read_events(void)
{
    char cb[CMSG_SPACE(sizeof(int) * 8)];
    struct iovec v = { in + inn, sizeof in - inn };
    struct msghdr mh = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = cb, .msg_controllen = sizeof cb };
    ssize_t r = recvmsg(wl, &mh, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
        fprintf(stderr, "not-wl: the compositor went away\n");
        exit(0);
    }
    if (r < 0)
        return;
    static int fds[16], nfds;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            int k = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < k && nfds < 16; i++)
                memcpy(&fds[nfds++], CMSG_DATA(c) + i * sizeof(int), sizeof(int));
        }
    inn += (size_t)r;
    size_t at = 0;
    while (inn - at >= 8) {
        uint32_t obj = uval(in + at), so = uval(in + at + 4), size = so >> 16;
        if (size < 8 || size > inn - at)
            break;
        int fd = -1;
        if (obj == keyboard && keyboard && (so & 0xFFFF) == 0 && nfds) {   /* (the keymap's fd) */
            fd = fds[0];
            memmove(fds, fds + 1, sizeof(int) * (size_t)--nfds);
        }
        event(obj, so & 0xFFFF, in + at + 8, size - 8, fd);
        at += size;
    }
    memmove(in, in + at, inn - at);
    inn -= at;
}

static void roundtrip(void)
{
    roundtrip_cb = new_id();
    roundtrip_done = 0;
    req(1, 0, "n", roundtrip_cb);       /* wl_display.sync */
    flush_out();
    while (!roundtrip_done) {
        struct pollfd p = { wl, POLLIN, 0 };
        if (poll(&p, 1, 5000) <= 0) {
            fprintf(stderr, "not-wl: the compositor does not answer\n");
            exit(1);
        }
        read_events();
    }
}

/* ---- NOT's messages ---- */

static void handle(const struct bkmsg *m, const char *data, int fd)
{
    struct win *w = win_of(m->id);
    switch (m->type) {
    case BKM_CREATE:
        if (!w)
            for (int i = 0; i < NWIN && !w; i++)
                if (!win[i].used)
                    w = &win[i];
        if (!w)
            break;
        memset(w, 0, sizeof *w);
        w->used = 1, w->id = m->id, w->owner = m->owner, w->popup = m->kind == BK_POPUP;
        w->x = m->a[0], w->y = m->a[1], w->w = m->a[2], w->h = m->a[3];
        break;
    case BKM_DESTROY:
        if (!w)
            break;
        unmap_window(w);
        drop_buffer(w);
        if (ptr_win == w)
            ptr_win = 0;
        w->used = 0;
        focus_update();
        break;
    case BKM_CONFIGURE:
        if (!w)
            break;
        w->x = m->a[0], w->y = m->a[1], w->w = m->a[2], w->h = m->a[3];
        if (w->subsurface) {
            struct win *h = host_of(w);
            if (h) {
                req(w->subsurface, 1, "ii", w->x - h->x, w->y - h->y);
                req(h->surface, 6, "");
            }
        }
        break;
    case BKM_SHOW:
        if (!w)
            break;
        w->shown = m->kind != 0;
        if (w->shown)
            map_window(w);
        else
            unmap_window(w);
        break;
    case BKM_TITLE: {
        if (!w)
            break;
        size_t l = m->len < sizeof w->title - 1 ? m->len : sizeof w->title - 1;
        memcpy(w->title, data, l);
        w->title[l] = 0;
        if (w->toplevel)
            req(w->toplevel, 2, "s", w->title);
        break;
    }
    case BKM_BUFFER:
        if (!w || fd < 0)
            break;
        drop_buffer(w);
        w->bw = m->a[2], w->bh = m->a[3];
        w->pool = new_id();
        req(shm, 0, "nhi", w->pool, fd, w->bw * w->bh * 4);             /* create_pool */
        flush_out();                    /* (the fd sent: ours closed below) */
        w->buffer = new_id();
        req(w->pool, 0, "niiiiu", w->buffer, 0, w->bw, w->bh, w->bw * 4, 1u /* XRGB8888 */);
        w->dmg[0] = 0, w->dmg[1] = 0, w->dmg[2] = w->bw, w->dmg[3] = w->bh;
        break;
    case BKM_PRESENT:
        if (!w)
            break;
        if (w->dmg[0] >= w->dmg[2] || w->dmg[1] >= w->dmg[3])
            memcpy(w->dmg, m->a, sizeof w->dmg);
        else {
            if (m->a[0] < w->dmg[0]) w->dmg[0] = m->a[0];
            if (m->a[1] < w->dmg[1]) w->dmg[1] = m->a[1];
            if (m->a[2] > w->dmg[2]) w->dmg[2] = m->a[2];
            if (m->a[3] > w->dmg[3]) w->dmg[3] = m->a[3];
        }
        w->want_present = 1;
        if (w->shown)
            commit_pixels(w);
        break;
    case BKM_STATE:
        if (!w || !w->toplevel)
            break;
        if (m->kind == BK_STATE_MAXIMIZED && !w->maximized)
            req(w->toplevel, 9, "");
        else if (m->kind == BK_STATE_NORMAL && w->maximized)
            req(w->toplevel, 10, "");
        else if (m->kind == BK_STATE_MINIMIZED)
            req(w->toplevel, 13, "");
        break;
    case BKM_MOVESIZE: {                /* the compositor's move (kind 0) or resize (kind: the edges, Wayland's) */
        struct win *t = w;
        while (t && !t->toplevel && t->owner)
            t = win_of(t->owner);
        if (t && t->toplevel && seat && ptr_serial) {
            if (m->kind == 0)
                req(t->toplevel, 5, "ou", seat, ptr_serial);
            else
                req(t->toplevel, 6, "ouu", seat, ptr_serial, (uint32_t)m->kind);
            if (ptr_win)                /* (the compositor has the button now: its release never comes here) */
                tell(BKM_POINTER, ptr_win->id, 1, ptr_x, ptr_y, ptr_win->x + ptr_x, ptr_win->y + ptr_y, BK_PTR_UP);
        }
        break;
    }
    case BKM_CURSOR: {
        if (!w)
            break;
        size_t l = m->len < sizeof w->cursor - 1 ? m->len : sizeof w->cursor - 1;
        memcpy(w->cursor, data, l);
        w->cursor[l] = 0;
        if (w == ptr_win)
            cursor_show();
        break;
    }
    case BKM_FILEDIALOG: {              /* (no chooser here: comdlg32's own) */
        struct bkmsg r = { BKM_FILEDIALOG, 0, m->id, m->owner, { 0, 0, 0, 0 }, 2, 0 };
        send(sock, &r, sizeof r, MSG_NOSIGNAL);
        break;
    }
    case BKM_SYNC: {
        int i = 0;
        while (i < 64 && sync_cb[i])
            i++;
        if (i == 64) {                  /* (too many at once: answered now) */
            tell(BKM_SYNC, m->id, 0, 0, 0, 0, 0, 0);
            break;
        }
        sync_cb[i] = new_id();
        sync_cookie[i] = m->id;
        req(1, 0, "n", sync_cb[i]);
        break;
    }
    default:                            /* (BKM_ABOVE, BKM_WARP, BKM_SHAPE, BKM_FOCUS: not a Wayland client's) */
        break;
    }
    if (fd >= 0)
        close(fd);
}

static void read_not(void)
{
    struct bkmsg m;
    char cb[CMSG_SPACE(sizeof(int))];
    struct iovec v = { &m, sizeof m };
    struct msghdr mh = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = cb, .msg_controllen = sizeof cb };
    ssize_t r = recvmsg(sock, &mh, MSG_WAITALL | MSG_CMSG_CLOEXEC);
    if (r != (ssize_t)sizeof m)
        exit(0);                        /* (NOT gone) */
    int fd = -1;
    struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
    if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
        memcpy(&fd, CMSG_DATA(c), sizeof fd);
    static char data[BKM_MAX];
    if (m.len > sizeof data || (m.len && recv(sock, data, m.len, MSG_WAITALL) != (ssize_t)m.len))
        exit(0);
    handle(&m, data, fd);
}

static int connect_display(const char *name)
{
    if (!name || !*name)
        name = getenv("WAYLAND_DISPLAY");
    if (!name || !*name)
        name = "wayland-0";
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (name[0] == '/')
        snprintf(a.sun_path, sizeof a.sun_path, "%s", name);
    else if (dir)
        snprintf(a.sun_path, sizeof a.sun_path, "%s/%s", dir, name);
    else
        return -1;
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
        if (s >= 0)
            close(s);
        return -1;
    }
    return s;
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    wl = connect_display(argc > 1 ? argv[1] : 0);
    if (wl < 0) {
        fprintf(stderr, "not-wl: no Wayland display\n");
        return 1;
    }
    registry = new_id();
    req(1, 1, "n", registry);           /* get_registry */
    roundtrip();                        /* (the globals bound) */
    roundtrip();                        /* (their first events: the seat's capabilities, the output's mode) */
    if (!compositor || !shm || !wm_base) {
        fprintf(stderr, "not-wl: the compositor lacks wl_compositor, wl_shm or xdg_wm_base\n");
        return 1;
    }
    tell(BKM_HELLO, 0, 0, 0, 0, 0, 0, 0);       /* (no capabilities: positions are the compositor's) */
    if (out_w > 0)
        tell(BKM_WORKAREA, 0, 0, 0, 0, out_w, out_h, 0);
    for (;;) {
        flush_out();
        struct pollfd p[2] = { { sock, POLLIN, 0 }, { wl, POLLIN, 0 } };
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return 1;
        }
        if (p[0].revents & (POLLIN | POLLHUP | POLLERR))
            read_not();
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR))
            read_events();
    }
}

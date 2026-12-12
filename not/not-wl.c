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
   from the compositor's keymap, XKB's text: levels 1-4 of the first group, dead keys none; else the US
   layout's). The host's focus (xdg_toplevel's "activated") told as BKM_FOCUS; its maximize and close as
   BKM_STATE and BKM_CLOSE; a size it asks for as BKM_CONFIGURE. Cursors by name through cursor-shape-v1 where
   the compositor has it. BKM_MOVESIZE (a caption or a border pressed, NOT's move/size loop not run:
   BK_CAN_POSITION not told) starts the compositor's interactive move or resize. The work area: the first
   output's size. SetCursorPos (BKM_WARP) within the window the pointer is in: a pointer lock's position hint
   (pointer-constraints), the one way Wayland has. Window shapes (SetWindowRgn) as the input region: the
   pixels outside still drawn. The host's file chooser as not-x11's (zenity, kdialog: a program). Not here:
   keeping a window above (Wayland's clients cannot).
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
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "backend_proto.h"
#include "keysyms.h"
#include "hostlook.h"
#include "hostdlg.h"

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

/* a message to NOT with an fd attached (BKM_CLIP's text) */
static void tell_fd(uint32_t type, int32_t a0, int32_t a1, int32_t kind, int fd)
{
    struct bkmsg m = { type, 0, 0, 0, { a0, a1, 0, 0 }, kind, 0 };
    if (!greeted)
        return;
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    memset(&cm, 0, sizeof cm);
    struct iovec v = { &m, sizeof m };
    struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
    struct cmsghdr *c = CMSG_FIRSTHDR(&h);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    ssize_t n = sendmsg(sock, &h, MSG_NOSIGNAL);
    if (n >= 0 && (size_t)n < sizeof m && send(sock, (char *)&m + n, sizeof m - (size_t)n, MSG_NOSIGNAL) < 0)
        n = -1;
    if (n < 0)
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

static uint32_t registry, compositor, subcompositor, shm, wm_base, seat, output, cursor_mgr, constraints;
static uint32_t exporter;               /* zxdg_exporter_v2 (xdg-foreign; 0123): none, no owner for the portal's */
static uint32_t data_mgr, data_dev;     /* the clipboard: wl_data_device_manager, the seat's wl_data_device */
static uint32_t lock;                   /* a pointer lock for SetCursorPos: its hint set once locked, then let go */
static int32_t lock_x, lock_y;          /* (surface-local) */
static uint32_t lock_surface;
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
    uint32_t exported;                  /* zxdg_exported_v2: the toplevel for other clients (the portal's dialogs) */
    char handle[128];                   /* its handle (empty: not told yet) */
    uint32_t pool, buffer;
    int32_t bw, bh;                     /* the buffer's size */
    int32_t dmg[4];                     /* what changed since the last commit (l t r b; l >= r none) */
    char title[256];
    char cursor[48];
    int shaped, shape_n;
    int32_t shape[64][4];               /* l t r b (the window's top left 0 0) */
} win[NWIN];

static void shape_apply(struct win *w)
{
    if (!w->surface)
        return;
    if (!w->shaped) {
        req(w->surface, 5, "o", 0);                                     /* set_input_region: all */
    } else {
        uint32_t r = new_id();
        req(compositor, 1, "n", r);                                     /* create_region */
        for (int i = 0; i < w->shape_n; i++)
            req(r, 1, "iiii", w->shape[i][0], w->shape[i][1], w->shape[i][2] - w->shape[i][0],
                w->shape[i][3] - w->shape[i][1]);                      /* add */
        req(w->surface, 5, "o", r);
        req(r, 0, "");
    }
    req(w->surface, 6, "");
}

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
    if (w->shaped)
        shape_apply(w);         /* (its commit before the role: harmless, the state is kept) */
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
    if (exporter) {                     /* (its handle: a dialog of another client's kept over it, the portal's) */
        w->exported = new_id();
        w->handle[0] = 0;
        req(exporter, 1, "no", w->exported, w->surface);                /* export_toplevel */
    }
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
    if (w->exported)
        req(w->exported, 0, "");
    w->exported = 0;
    w->handle[0] = 0;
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

/* ---- the compositor's keymap (XKB's text form): each key's groups (4 at most), levels 1-4, as characters ----
   Read: xkb_keycodes' <NAME> = code (and aliases), xkb_symbols' key <NAME> { ... [ sym, sym, ... ] } (several
   lists: the groups; symbols[GroupN]= [ ... ]: group N). The symbols by name: letters, digits, ASCII's and
   Latin-1's names, X's legacy ones (keysyms.h: Cyrillic_shorti...), Unnnn, 0xNNNN; others (dead keys,
   functions) none. Levels: 1, 2 shift, 3 AltGr (Mod5), 4 both. The group: wl_keyboard.modifiers'. The layouts'
   names: xkb_symbols' own ("pc+us+de(nodeadkeys):2+inet(evdev)"), told NOT (BKM_LAYOUT) with the group. */

static uint32_t kmap[4][256][4];        /* by group, evdev code: the levels' characters (0 none) */
static uint8_t kmap_known[4][256];      /* the keymap has the key (its characters, or none: dead keys) */
static int kmap_have, kgroup;
static char kl_text[256] = "us\n";      /* (BKM_LAYOUT's body) */

/* the active group's typing keys to NOT (BKM_KEYMAP, before BKM_LAYOUT: ToUnicode, VkKeyScan, MapVirtualKey) */
static void keymap_tell(void)
{
    uint8_t body[64 * 20];
    uint32_t n = 0;
    for (uint32_t key = 2; key <= 0x56 && n + 20 <= sizeof body; key++) {
        if (key > 53 && key != 0x56)
            continue;                   /* (the main block's and the 102nd key: those layouts move) */
        int g = kmap_known[kgroup][key] ? kgroup : 0;
        uint32_t ch[4], vk = vk_tab[key];
        memcpy(ch, kmap[g][key], sizeof ch);
        if (ch[0] >= 'a' && ch[0] <= 'z')
            vk = ch[0] - 32;
        if (!vk || ch[0] <= 0x20)
            continue;
        if (ch[2] == ch[0] && ch[3] == ch[1])
            ch[2] = ch[3] = 0;          /* (no AltGr level: nothing typed with it) */
        memset(body + n, 0, 20);
        body[n] = (uint8_t)key, body[n + 1] = (uint8_t)vk;
        memcpy(body + n + 4, ch, 16);
        n += 20;
    }
    struct bkmsg m = { BKM_KEYMAP, n, 0, 0, { 0, 0, 0, 0 }, 0, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { body, n } };
    struct msghdr h = { 0, 0, v, 2, 0, 0, 0 };
    if (greeted && kmap_have && sendmsg(sock, &h, MSG_NOSIGNAL) != (ssize_t)(sizeof m + n))
        exit(0);
}

static void layout_tell(void)
{
    keymap_tell();
    size_t n = strlen(kl_text);
    struct bkmsg m = { BKM_LAYOUT, (uint32_t)n, 0, 0, { 0, 0, 0, 0 }, kgroup, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { kl_text, n } };
    struct msghdr h = { 0, 0, v, 2, 0, 0, 0 };
    if (greeted && sendmsg(sock, &h, MSG_NOSIGNAL) != (ssize_t)(sizeof m + n))
        exit(0);
}

/* the layouts in xkb_symbols' name (s, n bytes): each part "name(variant):group", the options' files skipped */
static void layouts_named(const char *s, size_t n)
{
    static const char *const opt[] = { "pc", "inet", "group", "level3", "level5", "compose", "ctrl", "altwin",
        "terminate", "keypad", "kpdl", "capslock", "shift", "eurosign", "rupeesign", "nbsp", "japan", "korean",
        "srvr_ctrl", "caps", "numpad", "mod_led", "parens", "lv3", "lv5", "typo", "apl", "grp", "evdev", "macintosh_vndr" };
    char lay[4][24] = { "" }, var[4][32] = { "" };
    int any = 0;
    for (size_t i = 0; i < n;) {
        size_t j = i, nm, vs = 0, ve = 0;
        while (j < n && s[j] != '+')
            j++;
        for (nm = i; nm < j && s[nm] != '(' && s[nm] != ':'; nm++)
            ;
        if (nm < j && s[nm] == '(') {
            vs = nm + 1;
            for (ve = vs; ve < j && s[ve] != ')'; ve++)
                ;
        }
        int g = 1;
        for (size_t k = i; k < j; k++)
            if (s[k] == ':')
                g = atoi(s + k + 1);
        int skip = nm == i || nm - i >= sizeof lay[0] || g < 1 || g > 4;
        for (unsigned k = 0; !skip && k < sizeof opt / sizeof opt[0]; k++)
            skip = strlen(opt[k]) == nm - i && !memcmp(opt[k], s + i, nm - i);
        if (!skip && !lay[g - 1][0]) {
            memcpy(lay[g - 1], s + i, nm - i);
            if (ve > vs && ve - vs < sizeof var[0])
                memcpy(var[g - 1], s + vs, ve - vs);
            any = 1;
        }
        i = j + 1;
    }
    if (!any)
        return;
    int last = 0;
    for (int g = 0; g < 4; g++)
        if (lay[g][0])
            last = g;
    char l[128] = "", v[160] = "";     /* (4 names of 23 at most, 4 variants of 31: room for all) */
    for (int g = 0; g <= last; g++) {
        strcat(strcat(l, g ? "," : ""), lay[g][0] ? lay[g] : "us");
        strcat(strcat(v, g ? "," : ""), var[g]);
    }
    snprintf(kl_text, sizeof kl_text, "%s\n%s", l, v);
}

static const char *const latin1[] = {   /* 0xA0.. 0xFF */
    "nobreakspace", "exclamdown", "cent", "sterling", "currency", "yen", "brokenbar", "section", "diaeresis",
    "copyright", "ordfeminine", "guillemotleft", "notsign", "hyphen", "registered", "macron", "degree",
    "plusminus", "twosuperior", "threesuperior", "acute", "mu", "paragraph", "periodcentered", "cedilla",
    "onesuperior", "masculine", "guillemotright", "onequarter", "onehalf", "threequarters", "questiondown",
    "Agrave", "Aacute", "Acircumflex", "Atilde", "Adiaeresis", "Aring", "AE", "Ccedilla", "Egrave", "Eacute",
    "Ecircumflex", "Ediaeresis", "Igrave", "Iacute", "Icircumflex", "Idiaeresis", "ETH", "Ntilde", "Ograve",
    "Oacute", "Ocircumflex", "Otilde", "Odiaeresis", "multiply", "Oslash", "Ugrave", "Uacute", "Ucircumflex",
    "Udiaeresis", "Yacute", "THORN", "ssharp", "agrave", "aacute", "acircumflex", "atilde", "adiaeresis",
    "aring", "ae", "ccedilla", "egrave", "eacute", "ecircumflex", "ediaeresis", "igrave", "iacute",
    "icircumflex", "idiaeresis", "eth", "ntilde", "ograve", "oacute", "ocircumflex", "otilde", "odiaeresis",
    "division", "oslash", "ugrave", "uacute", "ucircumflex", "udiaeresis", "yacute", "thorn", "ydiaeresis" };
static const char *const ascii[] = {    /* 0x20.. 0x7E */
    "space", "exclam", "quotedbl", "numbersign", "dollar", "percent", "ampersand", "apostrophe", "parenleft",
    "parenright", "asterisk", "plus", "comma", "minus", "period", "slash", "0", "1", "2", "3", "4", "5", "6",
    "7", "8", "9", "colon", "semicolon", "less", "equal", "greater", "question", "at" };
static const struct { const char *n; uint32_t c; } ascii2[] = {
    { "bracketleft", '[' }, { "backslash", '\\' }, { "bracketright", ']' }, { "asciicircum", '^' },
    { "underscore", '_' }, { "grave", '`' }, { "braceleft", '{' }, { "bar", '|' }, { "braceright", '}' },
    { "asciitilde", '~' }, { "EuroSign", 0x20AC }, { "Return", '\r' }, { "BackSpace", 8 }, { "Tab", 9 },
    { "Escape", 27 }, { "KP_Enter", '\r' }, { "KP_Divide", '/' }, { "KP_Multiply", '*' },
    { "KP_Subtract", '-' }, { "KP_Add", '+' } };

static uint32_t sym_char(const char *s, size_t n)
{
    char b[48];
    if (!n || n >= sizeof b)
        return 0;
    memcpy(b, s, n);
    b[n] = 0;
    if (n == 1 && ((b[0] >= 'a' && b[0] <= 'z') || (b[0] >= 'A' && b[0] <= 'Z')))
        return (uint8_t)b[0];
    for (unsigned i = 0; i < sizeof ascii / sizeof ascii[0]; i++)
        if (!strcmp(b, ascii[i]))
            return 0x20 + i;
    for (unsigned i = 0; i < sizeof ascii2 / sizeof ascii2[0]; i++)
        if (!strcmp(b, ascii2[i].n))
            return ascii2[i].c;
    for (unsigned i = 0; i < sizeof latin1 / sizeof latin1[0]; i++)
        if (!strcmp(b, latin1[i]))
            return 0xA0 + i;
    if (b[0] == 'U' && n >= 5 && n <= 7)
        return (uint32_t)strtoul(b + 1, 0, 16);
    for (size_t i = 0; i < sizeof keysym_ucs / sizeof keysym_ucs[0]; i++)
        if (!strcmp(b, keysym_ucs[i].name))
            return keysym_ucs[i].uc;
    if (b[0] == '0' && b[1] == 'x') {   /* (a keysym by number: Unicode's 0x100XXXX, Latin-1's as is) */
        uint32_t k = (uint32_t)strtoul(b, 0, 16);
        return k >= 0x1000000 ? k - 0x1000000 : k >= 0x20 && k <= 0xFF ? k : 0;
    }
    return 0;
}

static void kmap_read(const char *t, size_t len)
{
    static struct { char name[8]; int code; } kc[512];
    int nkc = 0;
    const char *end = t + len;
    const char *p = strstr(t, "xkb_keycodes");
    const char *sy = strstr(t, "xkb_symbols");
    if (!p || !sy)
        return;
    while (p < sy && nkc < 512) {       /* <NAME> = N;  alias <A> = <B>; */
        const char *lt = memchr(p, '<', (size_t)(sy - p));
        if (!lt)
            break;
        const char *gt = memchr(lt, '>', (size_t)(sy - lt));
        if (!gt || gt - lt - 1 >= 8)
            break;
        const char *q = gt + 1;
        while (q < sy && (*q == ' ' || *q == '\t'))
            q++;
        if (q < sy && *q == '=') {
            q++;
            while (q < sy && *q == ' ')
                q++;
            int code = -1;
            if (*q >= '0' && *q <= '9')
                code = atoi(q);
            else if (*q == '<') {       /* (an alias: the other's code) */
                const char *g2 = memchr(q, '>', (size_t)(sy - q));
                for (int i = 0; g2 && i < nkc; i++)
                    if ((size_t)(g2 - q - 1) == strlen(kc[i].name) && !memcmp(q + 1, kc[i].name, (size_t)(g2 - q - 1)))
                        code = kc[i].code;
            }
            if (code >= 8 && code < 256 + 8) {
                memcpy(kc[nkc].name, lt + 1, (size_t)(gt - lt - 1));
                kc[nkc].name[gt - lt - 1] = 0;
                kc[nkc++].code = code - 8;
            }
        }
        p = gt + 1;
    }
    memset(kmap, 0, sizeof kmap);
    memset(kmap_known, 0, sizeof kmap_known);
    const char *nq = sy + strlen("xkb_symbols");               /* (its name: the layouts) */
    while (nq < end && (*nq == ' ' || *nq == '\t'))
        nq++;
    const char *ne = nq < end && *nq == '"' ? memchr(nq + 1, '"', (size_t)(end - nq - 1)) : 0;
    if (ne)
        layouts_named(nq + 1, (size_t)(ne - nq - 1));
    for (p = sy; (p = strstr(p, "key <")) && p < end;) {
        const char *gt = strchr(p + 5, '>');
        if (!gt)
            break;
        int code = -1;
        for (int i = 0; i < nkc; i++)
            if ((size_t)(gt - p - 5) == strlen(kc[i].name) && !memcmp(p + 5, kc[i].name, (size_t)(gt - p - 5)))
                code = kc[i].code;
        const char *close = strchr(gt, '}');
        p = gt + 1;
        if (code < 0 || code >= 256 || !close)
            continue;
        int seq = 0;                    /* (the lists: "[ " starts one; type[group1]= is no list) */
        for (const char *br = gt; (br = memchr(br, '[', (size_t)(close - br))) && br < close; br++) {
            if (br[1] != ' ' && br[1] != '\t')
                continue;
            int g = seq++;
            const char *bk = br;        /* (symbols[GroupN]= [: group N) */
            while (bk > gt && (bk[-1] == ' ' || bk[-1] == '\t'))
                bk--;
            if (bk > gt && bk[-1] == '=' && bk - 1 > gt && bk[-2] == ']') {
                const char *d = bk - 2;
                while (d > gt && d[-1] >= '0' && d[-1] <= '9')
                    d--;
                if (d < bk - 2)
                    g = atoi(d) - 1;
            }
            if (g < 0 || g > 3)
                continue;
            const char *q = br + 1, *rb = memchr(q, ']', (size_t)(close - q));
            kmap_known[g][code] = 1;
            for (int lv = 0; rb && lv < 4 && q < rb; lv++) {
                while (q < rb && (*q == ' ' || *q == ',' || *q == '\t'))
                    q++;
                const char *s = q;
                while (q < rb && *q != ',' && *q != ' ')
                    q++;
                kmap[g][code][lv] = sym_char(s, (size_t)(q - s));
            }
        }
    }
    kmap_have = 1;
    layout_tell();
}

static uint32_t char_of(uint32_t key)
{
    int shift = (mods & 1) != 0, caps = (locked & 2) != 0, ctrl = (mods & 4) != 0;
    int g = key < 256 && kmap_known[kgroup][key] ? kgroup : 0;     /* (a key the group has not: group 1's) */
    if (kmap_have && key < 256 && kmap_known[g][key] && !(key >= 71 && key <= 83) && key != 96 && key != 98) {
        int altgr = (mods & 0x80) != 0;
        int lv = (altgr ? 2 : 0) + shift;
        const uint32_t *k = kmap[g][key];
        uint32_t c = k[lv] ? k[lv] : lv == 3 ? k[2] : altgr ? 0 : k[0];
        uint32_t lo = k[0], hi = k[1];
        if (caps && !altgr && lo != hi && (c == lo || c == hi))     /* (Caps Lock: a letter's other case) */
            if ((lo >= 'a' && lo <= 'z') || (lo >= 0xDF && lo <= 0x24F && lo != 0xF7) || (lo >= 0x3AC && lo <= 0x3CE) ||
                (lo >= 0x430 && lo <= 0x45F) || (lo >= 0x491 && lo <= 0x4FF))
                c = c == lo ? hi : lo;
        if (ctrl && !altgr && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            c &= 0x1F;
        return c;
    }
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
    else if (!strcmp(iface, "zwp_pointer_constraints_v1") && !constraints)
        BIND(constraints, 1);
    else if (!strcmp(iface, "wl_data_device_manager") && !data_mgr)
        BIND(data_mgr, 3);
    else if (!strcmp(iface, "zxdg_exporter_v2") && !exporter)
        BIND(exporter, 1);
#undef BIND
    if (seat && data_mgr && !data_dev) {
        data_dev = new_id();
        req(data_mgr, 1, "no", data_dev, seat);        /* get_data_device */
    }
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

/* ---- the clipboard (BKM_CLIP): NOT's text and image (PNG) as our wl_data_source, the selection; the host's
   selection read through a pipe (its text/plain;charset=utf-8, else UTF8_STRING or text/plain), then its
   image/png through another ---- */

static uint32_t src;                    /* ours, while it is the selection */
static char *clip_text, *clip_png;
static uint32_t clip_len, clip_png_len;
static struct offer { uint32_t id; int kinds; } offers[8];     /* kinds: 1 utf-8 text/plain, 2 UTF8_STRING, 4 text/plain,
                                                                   8 image/png */
static uint32_t sel_offer;              /* the selection's offer (kept till the next) */
static int sel_fd = -1;                 /* its text or image coming */
static int sel_png, sel_text_sent;      /* (the image's coming; the text went before it) */
static int clip_dirty;                  /* (NOT's changed: the selection to set) */
static char *sel_buf;
static size_t sel_len, sel_cap;

static struct offer *offer_of(uint32_t id)
{
    for (int i = 0; i < 8; i++)
        if (offers[i].id == id && id)
            return &offers[i];
    return 0;
}

static void offer_drop(uint32_t id)
{
    struct offer *o = offer_of(id);
    if (o)
        o->id = 0;
    if (id)
        req(id, 2, "");                 /* wl_data_offer.destroy */
}

/* NOT's: its text (kind 1), its image (kind 2, a PNG; a[1]: with the text, not instead), nothing (kind 0) */
static void clip_offer(const struct bkmsg *m, int fd)
{
    char **to = m->kind == 2 ? &clip_png : &clip_text;
    uint32_t *to_len = m->kind == 2 ? &clip_png_len : &clip_len;
    if (m->kind != 2 || !m->a[1]) {     /* (a new offer: the old one gone) */
        free(clip_text), free(clip_png);
        clip_text = clip_png = 0, clip_len = clip_png_len = 0;
    }
    if ((m->kind == 1 || m->kind == 2) && fd >= 0 && m->a[0] >= 0 && (*to = malloc((size_t)m->a[0] + 1))) {
        *to_len = (uint32_t)m->a[0];
        if (pread(fd, *to, *to_len, 0) != (ssize_t)*to_len) {
            free(*to);
            *to = 0, *to_len = 0;
        }
    }
    clip_dirty = 1;                     /* (set when NOT's messages pause: its image follows its text, and the
                                           compositor takes one selection a serial) */
}

static void clip_publish(void)
{
    clip_dirty = 0;
    if (!data_dev)
        return;
    if (src)
        req(src, 1, "");                /* (the old one: destroyed) */
    src = 0;
    if (!clip_text && !clip_png) {
        req(data_dev, 1, "ou", 0, last_serial);        /* set_selection: none */
        return;
    }
    src = new_id();
    req(data_mgr, 0, "n", src);         /* create_data_source */
    static const char *const mimes[] = { "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING" };
    for (int i = 0; clip_text && i < 5; i++)
        req(src, 0, "s", mimes[i]);
    if (clip_png)
        req(src, 0, "s", "image/png");
    req(data_dev, 1, "ou", src, last_serial);
}

/* the offer's data as mime asked for, through a pipe (png: its image) */
static void sel_receive(uint32_t id, const char *mime, int png)
{
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0)
        return;
    if (sel_fd >= 0)
        close(sel_fd);
    sel_fd = p[0], sel_png = png;
    sel_len = 0;
    req(id, 1, "sh", mime, p[1]);       /* receive */
    flush_out();
    close(p[1]);
}

/* the selection's text or image read (as it comes): at its end, NOT's */
static void sel_read(void)
{
    if (sel_len + 65536 > sel_cap && sel_cap < (64u << 20)) {
        char *b = realloc(sel_buf, sel_cap ? sel_cap * 2 : 65536);
        if (b)
            sel_buf = b, sel_cap = sel_cap ? sel_cap * 2 : 65536;
    }
    ssize_t r = sel_len < sel_cap ? read(sel_fd, sel_buf + sel_len, sel_cap - sel_len) : 0;
    if (r > 0) {
        sel_len += (size_t)r;
        return;
    }
    if (r < 0 && (errno == EINTR || errno == EAGAIN))
        return;
    close(sel_fd);
    sel_fd = -1;
    int fd = memfd_create("not-wl-clip", MFD_CLOEXEC);
    if (fd >= 0 && write(fd, sel_buf, sel_len) == (ssize_t)sel_len) {
        tell_fd(BKM_CLIP, (int32_t)sel_len, sel_png ? sel_text_sent : 0, sel_png ? 2 : 1, fd);
        sel_text_sent |= !sel_png;
    }
    if (fd >= 0)
        close(fd);
    sel_len = 0;
    struct offer *o = offer_of(sel_offer);
    if (!sel_png && o && (o->kinds & 8))
        sel_receive(sel_offer, "image/png", 1);     /* (then its image) */
}

/* the host's selection changed (offer 0: none) */
static void selection(uint32_t id)
{
    if (sel_offer && sel_offer != id)
        offer_drop(sel_offer);
    sel_offer = id;
    struct offer *o = offer_of(id);
    if (!o || src)                      /* (none, or ours: nothing new) */
        return;
    const char *mime = o->kinds & 1 ? "text/plain;charset=utf-8" : o->kinds & 2 ? "UTF8_STRING" : o->kinds & 4 ? "text/plain" : 0;
    sel_text_sent = 0;
    if (mime)
        sel_receive(id, mime, 0);
    else if (o->kinds & 8)
        sel_receive(id, "image/png", 1);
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
    if (lock && obj == lock) {          /* locked: the hint, committed, then the lock let go (the pointer goes there) */
        if (op == 0) {
            req(lock, 1, "ii", lock_x * 256, lock_y * 256);             /* set_cursor_position_hint */
            req(lock_surface, 6, "");
        }
        req(lock, 0, "");
        lock = 0;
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
    if (data_dev && obj == data_dev) {
        if (op == 0) {                  /* data_offer: a new one, its types to come */
            for (int i = 0; i < 8; i++)
                if (!offers[i].id) {
                    offers[i] = (struct offer){ uval(a), 0 };
                    return;
                }
            req(uval(a), 2, "");        /* (no room: destroyed) */
        } else if (op == 5)             /* selection */
            selection(uval(a));
        else if (op == 1 && n >= 20)    /* enter (a drag: not taken) */
            offer_drop(uval(a + 16));
        return;
    }
    struct offer *of;
    if ((of = offer_of(obj))) {
        if (op == 0) {                  /* offer: a MIME type */
            const char *t = (const char *)a + 4;
            of->kinds |= !strcmp(t, "text/plain;charset=utf-8") ? 1 : !strcmp(t, "UTF8_STRING") ? 2 : !strcmp(t, "text/plain") ? 4
                       : !strcmp(t, "image/png") ? 8 : 0;
        }
        return;
    }
    if (src && obj == src) {
        if (op == 1 && fd >= 0) {       /* send: our text, or image, into the fd */
            int png = !strcmp((const char *)a + 4, "image/png");
            const char *d = png ? clip_png : clip_text;
            uint32_t dn = png ? clip_png_len : clip_len;
            for (uint32_t at = 0; d && at < dn;) {
                ssize_t k = write(fd, d + at, dn - at);
                if (k < 0 && errno == EINTR)
                    continue;
                if (k <= 0)
                    break;
                at += (uint32_t)k;
            }
        } else if (op == 2) {           /* cancelled: another's selection now */
            req(src, 1, "");
            src = 0;
            free(clip_text), free(clip_png);
            clip_text = clip_png = 0;
            clip_len = clip_png_len = 0;
        }
        if (fd >= 0)
            close(fd);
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
    for (int i = 0; i < NWIN && op == 0 && n >= 4; i++)
        if (win[i].used && win[i].exported && obj == win[i].exported) {        /* handle */
            uint32_t l = uval(a);
            if (l && l <= sizeof win[i].handle && l + 4 <= n)
                memcpy(win[i].handle, a + 4, l), win[i].handle[l - 1] = 0;
            return;
        }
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
        case 0:                                         /* keymap: format 1 (XKB v1 text), the fd, its size */
            if (uval(a) == 1 && fd >= 0) {
                size_t sz = uval(a + 4);
                void *mp = mmap(0, sz, PROT_READ, MAP_PRIVATE, fd, 0);
                if (mp != MAP_FAILED) {
                    kmap_read(mp, strnlen(mp, sz));
                    munmap(mp, sz);
                }
            }
            break;
        case 1:                                         /* enter (its serial: the clipboard's set_selection may
                                                           use it, the compositor taking only newer ones) */
            last_serial = uval(a);
            key_win = win_of_surface(uval(a + 4));
            break;
        case 2:                                         /* leave */
            key_win = 0;
            break;
        case 3: {                                       /* key */
            key_serial = last_serial = uval(a);
            uint32_t key = uval(a + 8), down = uval(a + 12) != 0;
            uint32_t vk = key < 128 ? vk_tab[key] : 0;
            if (kmap_have && key >= 2 && key <= 53) {   /* (a letter's key by what it types: AZERTY's A, M) */
                uint32_t l = kmap[kmap_known[kgroup][key] ? kgroup : 0][key][0];
                if (l >= 'a' && l <= 'z')
                    vk = l - 32;
            }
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
            if ((int)(uval(a + 16) & 3) != kgroup) {    /* (the group: the host's layout switched) */
                kgroup = (int)(uval(a + 16) & 3);
                layout_tell();
            }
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
        if (((obj == keyboard && keyboard && (so & 0xFFFF) == 0) || (obj == src && src && (so & 0xFFFF) == 1)) && nfds) {
            /* (the keymap's fd; a data source's send's) */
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

/* ---- the host's file chooser (BKM_FILEDIALOG), as not-x11's: a program run as a child, its answer on its
   stdout; tried in turn: $NOT_FILE_CHOOSER (its contract: not-x11.c's), not-portal (as not-x11's), zenity,
   kdialog (one missing, or
   refusing its options: the next; none: kind 2, comdlg32's own dialog). On our Wayland display. Kept over its
   owner only through the portal, and only with xdg-foreign: $NOT_PARENT_WINDOW wayland:HANDLE, the owner's
   zxdg_exported_v2 handle (0123); Wayland has no transient-for across clients otherwise ---- */

static char display_name[108];          /* (the display connected to: the chooser's too) */

static struct {
    uint64_t cookie;                    /* 0: none asked */
    int kind, flags, index, tried;      /* kind 0 open, 1 save, 2 a folder; tried: the programs gone through */
    uint64_t owner;                     /* NOT's window it belongs to (0: none) */
    char req[BKM_MAX];                  /* the request's body (title, directory, name, filters) */
    uint32_t reqlen;
    pid_t pid;
    int fd;                             /* its stdout */
    char out[BKM_MAX - sizeof(struct bkmsg)];
    uint32_t outlen;
} ch = { .fd = -1 };

static void chooser_reply(int kind, const char *body, uint32_t n, int32_t a0);

static void chooser_answer(int kind)
{
    char body[sizeof ch.out];
    uint32_t n = 0;
    for (uint32_t at = 0; kind == 0 && at < ch.outlen;) {      /* (lines: the paths, absolute ones) */
        uint32_t k = 0;
        while (at + k < ch.outlen && ch.out[at + k] != '\n')
            k++;
        if (k && ch.out[at] == '/' && n + k + 1 <= sizeof body) {
            memcpy(body + n, ch.out + at, k);
            n += k;
            body[n++] = 0;
        }
        at += k + 1;
    }
    if (kind == 0 && !n)
        kind = 1;
    chooser_reply(kind, body, n, 0);
}

/* the answer to NOT: kind 0 chosen, 1 cancelled, 2 none here; body (n bytes); a0 its a[0] */
static void chooser_reply(int kind, const char *body, uint32_t n, int32_t a0)
{
    struct bkmsg m = { BKM_FILEDIALOG, n, ch.cookie, 0, { a0, 0, 0, 0 }, kind, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { (void *)body, n } };
    struct msghdr h = { 0, 0, v, n ? 2 : 1, 0, 0, 0 };
    if (sendmsg(sock, &h, MSG_NOSIGNAL) != (ssize_t)(sizeof m + n))
        exit(0);
    ch.cookie = 0;
    ch.pid = 0;
}

/* a Windows pattern list ("*.txt;*.log", "*.*") as the host's ("*.txt *.log", "*") */
static void patterns(const char *w, char *o, size_t n)
{
    size_t k = 0;
    for (const char *p = w; *p && k + 2 < n;) {
        size_t m = strcspn(p, ";");
        if (m == 3 && !strncmp(p, "*.*", 3))
            m = 1;
        if (m && k + m + 2 < n) {
            if (k)
                o[k++] = ' ';
            memcpy(o + k, p, m);
            k += m;
        }
        p += m;
        p += *p == ';';
    }
    o[k] = 0;
}

/* not-portal's path: $NOT_PORTAL_BIN, else beside this program; 0: not there */
static int portal_path(char *p, size_t n)
{
    const char *e = getenv("NOT_PORTAL_BIN");
    if (e && *e)
        snprintf(p, n, "%s", e);
    else {
        ssize_t k = readlink("/proc/self/exe", p, n - 16);
        if (k <= 0)
            return 0;
        p[k] = 0;
        char *sl = strrchr(p, '/');
        snprintf(sl ? sl + 1 : p, n - (size_t)(sl ? sl + 1 - p : 0), "not-portal");
    }
    return access(p, X_OK) == 0;
}

/* the next program tried; 0: one runs, -1: none left */
static int chooser_run(void)
{
    static const char *progs[] = { "custom", "portal", "zenity", "kdialog" };
    const char *f[64];
    int nf = 0;
    for (uint32_t at = 0; at < ch.reqlen && nf < 64; at += (uint32_t)strlen(ch.req + at) + 1)
        f[nf++] = ch.req + at;
    const char *title = nf > 0 ? f[0] : "", *dir = nf > 1 && f[1][0] ? f[1] : getenv("HOME"), *name = nf > 2 ? f[2] : "";
    if (!dir)
        dir = "/";
    int pairs = nf > 3 ? (nf - 3) / 2 : 0, first = ch.index >= 1 && ch.index <= pairs ? ch.index - 1 : 0;
    static char args[64][1024];
    char *av[80];
    for (; ch.tried < 4; ch.tried++) {
        const char *prog = progs[ch.tried];
        int na = 0, multi = ch.kind == 0 && (ch.flags & 1);
        if (ch.kind >= 3) {             /* (a colour, a message box: hostdlg.h's; 0122) */
            if (ch.tried == 0) {
                const char *e = getenv("NOT_FILE_CHOOSER");
                if (!e || !*e)
                    continue;
                snprintf(args[63], sizeof args[63], "%s \"$@\"", e);
                av[na++] = "sh", av[na++] = "-c", av[na++] = args[63], av[na++] = "not-chooser";
            }
            if (!(na = hostdlg_argv(ch.tried, ch.kind, f, nf, (uint32_t)ch.flags, args, av, na)))
                continue;
        } else if (ch.tried == 0) {
            const char *e = getenv("NOT_FILE_CHOOSER");
            if (!e || !*e)
                continue;
            snprintf(args[63], sizeof args[63], "%s \"$@\"", e);    /* (a command line: the arguments after it) */
            av[na++] = "sh", av[na++] = "-c", av[na++] = args[63], av[na++] = "not-chooser";
            av[na++] = ch.kind == 2 ? "folder" : ch.kind ? "save" : multi ? "open-multiple" : "open";
            av[na++] = (char *)title, av[na++] = (char *)dir, av[na++] = (char *)name;
        } else if (ch.tried == 1) {     /* (the desktop portal: not-portal, beside us; 0122) */
            static char pp[4096];
            const char *off = getenv("NOT_PORTAL");
            if ((off && !strcmp(off, "0")) || !portal_path(pp, sizeof pp))
                continue;
            av[na++] = pp;
            av[na++] = ch.kind == 2 ? "folder" : ch.kind ? "save" : multi ? "open-multiple" : "open";
            av[na++] = (char *)title, av[na++] = (char *)dir, av[na++] = (char *)name;
        } else if (ch.tried == 2) {
            av[na++] = "zenity", av[na++] = "--file-selection";
            snprintf(args[0], sizeof args[0], "--title=%s", title);
            av[na++] = args[0];
            if (ch.kind == 2)
                av[na++] = "--directory";
            else if (ch.kind)
                av[na++] = "--save", av[na++] = "--confirm-overwrite";
            if (multi)
                av[na++] = "--multiple", av[na++] = "--separator=\n";
            snprintf(args[1], sizeof args[1], "--filename=%s/%s", dir, name);
            av[na++] = args[1];
            /* (no --attach: zenity 4 ignores it and means to drop it; NOT's own WM_TRANSIENT_FOR does it) */
        } else {
            av[na++] = "kdialog", av[na++] = "--title", av[na++] = (char *)title;
            av[na++] = ch.kind == 2 ? "--getexistingdirectory" : ch.kind ? "--getsavefilename" : "--getopenfilename";
            snprintf(args[0], sizeof args[0], ch.kind == 2 ? "%s" : "%s/%s", dir, name);
            av[na++] = args[0];
            args[1][0] = 0;             /* (its filter: "*.txt *.log|Name" lines) */
            for (int i = 0; i < pairs; i++) {
                int j = (first + i) % pairs;
                char pat[512];
                patterns(f[4 + 2 * j], pat, sizeof pat);
                size_t k = strlen(args[1]);
                snprintf(args[1] + k, sizeof args[1] - k, "%s%s|%s", k ? "\n" : "", pat, f[3 + 2 * j]);
            }
            if (args[1][0])
                av[na++] = args[1];
            if (multi)
                av[na++] = "--multiple", av[na++] = "--separate-output";
        }
        for (int i = 0; i < pairs && ch.tried != 3 && ch.kind < 2 && na < 76; i++) {     /* (the filters, the one shown first first) */
            int j = (first + i) % pairs;
            char pat[512];
            patterns(f[4 + 2 * j], pat, sizeof pat);
            snprintf(args[2 + i], sizeof args[2 + i], ch.tried == 2 ? "--file-filter=%s | %s" : "%s|%s",
                     f[3 + 2 * j], pat);
            av[na++] = args[2 + i];
        }
        av[na] = 0;
        int p[2];
        if (pipe2(p, O_CLOEXEC) < 0)
            return -1;
        pid_t pid = fork();
        if (pid < 0) {
            close(p[0]);
            close(p[1]);
            return -1;
        }
        if (!pid) {                     /* (on our Wayland display, whatever else the session has: GTK, Qt told so;
                                           no portal: that is the D-Bus session's desktop, maybe another screen) */
            if (display_name[0])
                setenv("WAYLAND_DISPLAY", display_name, 1);
            unsetenv("DISPLAY");
            setenv("GDK_DEBUG", "no-portals", 1);
            setenv("GTK_USE_PORTAL", "0", 1);
            setenv("GDK_BACKEND", "wayland", 1);
            setenv("QT_QPA_PLATFORM", "wayland", 1);
            struct win *o = ch.owner ? win_of(ch.owner) : 0;
            if (o && o->handle[0]) {    /* (its owner's xdg-foreign handle: the portal's, a custom chooser's) */
                char pw[160];
                snprintf(pw, sizeof pw, "wayland:%s", o->handle);
                setenv("NOT_PARENT_WINDOW", pw, 1);
            } else
                unsetenv("NOT_PARENT_WINDOW");
            dup2(p[1], 1);
            int null = open("/dev/null", O_RDONLY);
            if (null >= 0)
                dup2(null, 0);
            execvp(av[0], av);
            _exit(127);
        }
        close(p[1]);
        ch.pid = pid;
        ch.fd = p[0];
        ch.outlen = 0;
        fprintf(stderr, "not-wl: file chooser: %s\n", prog);
        return 0;
    }
    return -1;
}

/* its stdout readable: read; at its end, the answer (or the next program) */
static void chooser_read(void)
{
    size_t room = ch.outlen < sizeof ch.out ? sizeof ch.out - ch.outlen : 0;
    ssize_t n = room ? read(ch.fd, ch.out + ch.outlen, room) : 0;  /* (full: as its end) */
    if (n > 0) {
        ch.outlen += (uint32_t)n;
        return;
    }
    if (n < 0 && errno == EINTR)
        return;
    close(ch.fd);
    ch.fd = -1;
    int st = 0;
    while (waitpid(ch.pid, &st, 0) < 0 && errno == EINTR)
        ;
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (ch.kind >= 3) {                 /* (a colour, a message box: hostdlg.h reads the answer) */
        char body[8];
        uint32_t bn;
        int32_t a0;
        int r = hostdlg_parse(ch.tried, ch.kind, code, ch.out, ch.outlen, (uint32_t)ch.flags, body, &bn, &a0);
        if (r >= 0) {
            chooser_reply(r, body, bn, a0);
            return;
        }
    } else if (code == 0 || code == 1) {
        chooser_answer(code);
        return;
    }
    ch.tried++;                         /* (not there, or not like that: the next) */
    if (chooser_run() < 0)
        chooser_answer(2);
}

static void chooser_ask(const struct bkmsg *m, const char *data)
{
    if (ch.cookie) {                    /* (one at a time: the other's answer first) */
        struct bkmsg r = { BKM_FILEDIALOG, 0, m->id, 0, { 0, 0, 0, 0 }, 2, 0 };
        send(sock, &r, sizeof r, MSG_NOSIGNAL);
        return;
    }
    ch.cookie = m->id;
    ch.owner = m->owner;
    ch.kind = m->kind;
    ch.flags = m->a[0];
    ch.index = m->a[1];
    ch.tried = 0;
    ch.reqlen = m->len < sizeof ch.req ? m->len : (uint32_t)sizeof ch.req - 1;
    memcpy(ch.req, data, ch.reqlen);
    ch.req[ch.reqlen] = 0;
    if (chooser_run() < 0)
        chooser_answer(2);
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
    case BKM_FILEDIALOG:
        chooser_ask(m, data);
        break;
    case BKM_CLIP:
        clip_offer(m, fd);
        break;
    case BKM_SYNC: {
        if (clip_dirty)
            clip_publish();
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
    case BKM_SHAPE: {                   /* SetWindowRgn: where it takes input (its pixels stay whole: no alpha in NOT's) */
        if (!w)
            break;
        w->shape_n = 0;
        for (uint32_t k = 0; k + 16 <= m->len && w->shape_n < 64; k += 16)
            memcpy(w->shape[w->shape_n++], data + k, 16);
        w->shaped = m->len != 0;
        shape_apply(w);
        break;
    }
    case BKM_WARP: {                    /* SetCursorPos: within the window the pointer is in, by a pointer lock's
                                           hint (Wayland lets a client move the pointer no other way) */
        struct win *pw = ptr_win;
        int32_t lx = m->a[0] - (pw ? pw->x : 0), ly = m->a[1] - (pw ? pw->y : 0);
        if (!pw || !pw->surface || !constraints || !pointer || lock || lx < 0 || ly < 0 || lx >= pw->w || ly >= pw->h)
            break;
        lock = new_id();
        lock_x = lx, lock_y = ly, lock_surface = pw->surface;
        req(constraints, 1, "nooou", lock, pw->surface, pointer, 0, 1u /* oneshot */);
        break;
    }
    default:                            /* (BKM_ABOVE, BKM_SHAPE, BKM_FOCUS: not a Wayland client's) */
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
    snprintf(display_name, sizeof display_name, "%s", name);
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
    signal(SIGCHLD, SIG_DFL);           /* (the file chooser's exit status: ours to wait for) */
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
    layout_tell();                              /* (the keymap's, if it came first; else US English's, then its) */
    if (out_w > 0)
        tell(BKM_WORKAREA, 0, 0, 0, 0, out_w, out_h, 0);
    look_start(sock);                           /* (the host's look: hostlook.h, 0117) */
    atexit(look_stop);
    for (;;) {
        flush_out();
        struct pollfd p[5] = { { sock, POLLIN, 0 }, { wl, POLLIN, 0 }, { ch.fd, POLLIN, 0 }, { sel_fd, POLLIN, 0 },
                               { look_fd, POLLIN, 0 } };
        int r = poll(p, 5, clip_dirty ? 30 : -1);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return 1;
        }
        if (!r && clip_dirty) {
            clip_publish();
            continue;
        }
        if (p[0].revents & (POLLIN | POLLHUP | POLLERR))
            read_not();
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR))
            read_events();
        if (ch.fd >= 0 && (p[2].revents & (POLLIN | POLLHUP | POLLERR)))
            chooser_read();
        if (sel_fd >= 0 && (p[3].revents & (POLLIN | POLLHUP | POLLERR)))
            sel_read();
        if (look_fd >= 0 && (p[4].revents & (POLLIN | POLLHUP | POLLERR)))
            look_read(sock);
    }
}

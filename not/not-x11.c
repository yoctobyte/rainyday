/* not-x11: NOT's X11 display backend (ticket 0084, M4 step 6), a helper
   process NOT starts (backend_proto.h: its socket is fd 3; argv[1] the X
   display, empty: $DISPLAY). Each NOT top-level window is an X window
   (popups override-redirect, placed where win32k says); its pixels are
   NOT's shared memory, put to the window with MIT-SHM (the fd handed to
   the X server, no copy here) or, without it, with PutImage from our own
   mapping. Exposes are redrawn from that memory without asking NOT.
   Needs a TrueColor visual of depth 24 with 32-bit pixels 0x00RRGGBB (the
   usual one); other visuals: later.
   Any window manager (or none: then win32k's own positions and states are
   all there is): plain ICCCM/EWMH both ways. Maximized, minimized and
   topmost as _NET_WM_STATE (MAXIMIZED_VERT/HORZ, ABOVE) and WM_CHANGE_STATE;
   the manager's moves, sizes and states told to NOT (BKM_CONFIGURE, once
   they settle; BKM_STATE); _NET_WORKAREA told as the work area. The
   pointer warped (SetCursorPos) by Panorama's $PANORAMA_STATE socket when
   that is there and answers (Wayland-side pointers), else XWarpPointer.
   Activation both ways: the host's focus told (BKM_FOCUS), win32k's asked
   as _NET_ACTIVE_WINDOW (no manager: SetInputFocus).
   Window regions (SetWindowRgn, BKM_SHAPE) as the SHAPE extension's
   bounding shape, where the server has it.
   The clipboard's text both ways (BKM_CLIP): NOT's offered as the
   CLIPBOARD selection's owner (UTF8_STRING, STRING, TEXT; served whole: up to
   the server's request size); the host's fetched as UTF8_STRING (else
   STRING) when its owner changes, which XFIXES tells (without it: when
   ours is taken); an owner's INCR answer taken in its pieces. Images both
   ways as image/png (NOT makes and reads the PNGs).
     cc -O2 -o not-x11 not-x11.c $(pkg-config --cflags --libs xcb xcb-shm xcb-shape xcb-xfixes) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xcb/shape.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>
#include <xcb/xcbext.h>
#include <sys/uio.h>

#include "backend_proto.h"
#include "keysyms.h"
#include "hostlook.h"
#include "hostdlg.h"

enum { BK_TOPLEVEL, BK_POPUP };
#define BK_CAN_POSITION 1u

static xcb_connection_t *x;
static xcb_screen_t *scr;
static int shm;                         /* MIT-SHM with fds (1.2) */
static int sock = 3;
static xcb_atom_t a_net_wm_name, a_utf8, a_wm_delete, a_wm_protocols;
static xcb_atom_t a_active, a_state, a_max_v, a_max_h, a_hidden, a_above, a_change_state, a_wm_state, a_workarea, a_cur_desk;
static void tell(uint32_t type, uint64_t id, uint64_t owner, int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t kind);

#define NWIN 256
static struct win {
    uint64_t id;
    xcb_window_t xw;
    xcb_gcontext_t gc;
    xcb_shm_seg_t seg;                  /* 0: none */
    uint32_t *px;                       /* our mapping (read only) */
    int32_t w, h;                       /* the buffer's size */
    int popup, mapped, state, above;    /* state: BK_STATE_* as NOT last knows it */
    int32_t at[4];                      /* x y w h as NOT last placed it */
    int64_t asked;                      /* when (ms): the manager's answers to it settle first */
    int settle;                         /* a ConfigureNotify since: look again once settled */
} wins[NWIN];

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static struct win *win_of(uint64_t id)
{
    for (int i = 0; i < NWIN; i++)
        if (wins[i].xw && wins[i].id == id)
            return &wins[i];
    return 0;
}

static xcb_atom_t atom(const char *n)
{
    xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(x, xcb_intern_atom(x, 0, (uint16_t)strlen(n), n), 0);
    xcb_atom_t a = r ? r->atom : XCB_NONE;
    free(r);
    return a;
}

static void say(const struct bkmsg *m)
{
    if (send(sock, m, sizeof *m, MSG_NOSIGNAL) != (ssize_t)sizeof *m)
        exit(0);                        /* (NOT gone) */
}

/* a message with an fd attached */
static void say_fd(const struct bkmsg *m, int fd)
{
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    memset(&cm, 0, sizeof cm);
    struct iovec v = { (void *)m, sizeof *m };
    struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
    struct cmsghdr *c = CMSG_FIRSTHDR(&h);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    ssize_t n = sendmsg(sock, &h, MSG_NOSIGNAL);
    if (n >= 0 && (size_t)n < sizeof *m && send(sock, (const char *)m + n, sizeof *m - (size_t)n, MSG_NOSIGNAL) < 0)
        n = -1;
    if (n < 0)
        exit(0);
}

/* buffer pixels l t r b to the window */
static void put(struct win *w, int32_t l, int32_t t, int32_t r, int32_t b)
{
    if (!w->px)
        return;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > w->w) r = w->w;
    if (b > w->h) b = w->h;
    if (l >= r || t >= b)
        return;
    if (w->seg) {
        xcb_shm_put_image(x, w->xw, w->gc, (uint16_t)w->w, (uint16_t)w->h, (uint16_t)l, (uint16_t)t, (uint16_t)(r - l),
                          (uint16_t)(b - t), (int16_t)l, (int16_t)t, 24, XCB_IMAGE_FORMAT_Z_PIXMAP, 0, w->seg, 0);
        return;
    }
    /* (no MIT-SHM: PutImage, rows in pieces the request size allows) */
    uint32_t max = xcb_get_maximum_request_length(x) * 4 - 64, row = (uint32_t)(r - l) * 4;
    int32_t rows = (int32_t)(max / row);
    if (rows < 1)
        rows = 1;
    uint32_t *tmp = malloc((size_t)row * (size_t)rows);
    if (!tmp)
        return;
    for (int32_t y = t; y < b; y += rows) {
        int32_t n = b - y < rows ? b - y : rows;
        for (int32_t i = 0; i < n; i++)
            memcpy(tmp + (size_t)i * (size_t)(r - l), w->px + (size_t)(y + i) * (size_t)w->w + (size_t)l, row);
        xcb_put_image(x, XCB_IMAGE_FORMAT_Z_PIXMAP, w->xw, w->gc, (uint16_t)(r - l), (uint16_t)n, (int16_t)l, (int16_t)y,
                      0, 24, row * (uint32_t)n, (const uint8_t *)tmp);
    }
    free(tmp);
}

static void unbuffer(struct win *w)
{
    if (w->seg)
        xcb_shm_detach(x, w->seg);
    if (w->px)
        munmap(w->px, (size_t)w->w * (size_t)w->h * 4);
    w->seg = 0;
    w->px = 0;
}

static void create(const struct bkmsg *m)
{
    struct win *w = 0;
    for (int i = 0; i < NWIN && !w; i++)
        if (!wins[i].xw)
            w = &wins[i];
    if (!w || win_of(m->id))
        return;
    memset(w, 0, sizeof *w);
    w->id = m->id;
    w->popup = m->kind == BK_POPUP;
    memcpy(w->at, m->a, sizeof w->at);
    w->asked = now_ms();
    w->xw = xcb_generate_id(x);
    uint32_t vals[3] = { scr->black_pixel, m->kind == BK_POPUP, XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_BUTTON_PRESS |
                           XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_KEY_PRESS |
                           XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_PROPERTY_CHANGE |
                           XCB_EVENT_MASK_FOCUS_CHANGE };
    xcb_create_window(x, 24, w->xw, scr->root, (int16_t)m->a[0], (int16_t)m->a[1], (uint16_t)(m->a[2] > 0 ? m->a[2] : 1),
                      (uint16_t)(m->a[3] > 0 ? m->a[3] : 1), 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, scr->root_visual,
                      XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, vals);
    /* WM_NORMAL_HINTS: the position and size are the program's (USPosition, USSize) */
    uint32_t hints[18] = { 1 | 2, (uint32_t)m->a[0], (uint32_t)m->a[1], (uint32_t)m->a[2], (uint32_t)m->a[3] };
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, XCB_ATOM_WM_NORMAL_HINTS, XCB_ATOM_WM_SIZE_HINTS, 32, 18, hints);
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, a_wm_protocols, XCB_ATOM_ATOM, 32, 1, &a_wm_delete);
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8, 8, "not\0NOT\0");
    if (m->owner) {
        struct win *o = win_of(m->owner);
        if (o)
            xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 32, 1, &o->xw);
    }
    w->gc = xcb_generate_id(x);
    uint32_t gv = 0;
    xcb_create_gc(x, w->gc, w->xw, XCB_GC_GRAPHICS_EXPOSURES, &gv);
}

/* _NET_WM_STATE: add (1) or remove (0) one or two; asked of the manager once mapped, else the property itself */
static void net_state(struct win *w, int add, xcb_atom_t a1, xcb_atom_t a2)
{
    if (w->mapped) {
        xcb_client_message_event_t e;
        memset(&e, 0, sizeof e);
        e.response_type = XCB_CLIENT_MESSAGE;
        e.format = 32;
        e.window = w->xw;
        e.type = a_state;
        e.data.data32[0] = (uint32_t)add, e.data.data32[1] = a1, e.data.data32[2] = a2, e.data.data32[3] = 1;
        xcb_send_event(x, 0, scr->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                       (const char *)&e);
        return;
    }
    xcb_atom_t l[3];
    int n = 0;
    if (w->state == BK_STATE_MAXIMIZED)
        l[n++] = a_max_v, l[n++] = a_max_h;
    if (w->above)
        l[n++] = a_above;
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, a_state, XCB_ATOM_ATOM, 32, (uint32_t)n, l);
}

/* WM_HINTS: input (the manager gives focus), initial state normal (1) or iconic (3) */
static void iconic_hint(struct win *w, int iconic)
{
    uint32_t h[9] = { 1 | 2, 1, iconic ? 3u : 1u };
    xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 32, 9, h);
}

/* what win32k made it (NOT has already placed it: the manager's own maximize agrees, or does nothing) */
static void set_state(struct win *w, int st)
{
    int was = w->state;
    if (st == was)
        return;
    w->state = st;
    if (st == BK_STATE_MINIMIZED) {
        if (!w->mapped) {
            iconic_hint(w, 1);
            return;
        }
        xcb_client_message_event_t e;   /* (ICCCM 4.1.4) */
        memset(&e, 0, sizeof e);
        e.response_type = XCB_CLIENT_MESSAGE;
        e.format = 32;
        e.window = w->xw;
        e.type = a_change_state;
        e.data.data32[0] = 3;           /* IconicState */
        xcb_send_event(x, 0, scr->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                       (const char *)&e);
        return;
    }
    if (was == BK_STATE_MINIMIZED) {
        iconic_hint(w, 0);
        if (w->mapped)
            xcb_map_window(x, w->xw);   /* (normal again: mapped, ICCCM 4.1.4) */
    }
    if ((st == BK_STATE_MAXIMIZED) != (was == BK_STATE_MAXIMIZED))
        net_state(w, st == BK_STATE_MAXIMIZED, a_max_v, a_max_h);
}

/* the state the manager gave it (WM_STATE, _NET_WM_STATE), told NOT if new */
static void read_state(struct win *w)
{
    int st = BK_STATE_NORMAL, iconic = 0, mv = 0, mh = 0, hidden = 0;
    xcb_get_property_reply_t *r = xcb_get_property_reply(x, xcb_get_property(x, 0, w->xw, a_wm_state, a_wm_state, 0, 2), 0);
    if (r && xcb_get_property_value_length(r) >= 4)
        iconic = *(uint32_t *)xcb_get_property_value(r) == 3;
    free(r);
    r = xcb_get_property_reply(x, xcb_get_property(x, 0, w->xw, a_state, XCB_ATOM_ATOM, 0, 32), 0);
    if (r) {
        xcb_atom_t *l = xcb_get_property_value(r);
        for (int i = 0; i < xcb_get_property_value_length(r) / 4; i++)
            mv |= l[i] == a_max_v, mh |= l[i] == a_max_h, hidden |= l[i] == a_hidden;
    }
    free(r);
    if (iconic || hidden)
        st = BK_STATE_MINIMIZED;
    else if (mv && mh)
        st = BK_STATE_MAXIMIZED;
    if (!w->mapped || st == w->state)
        return;
    w->state = st;
    tell(BKM_STATE, w->id, 0, 0, 0, 0, 0, st);
}

/* where the manager put it (the window's own top left on the root, its size): told NOT once it settles */
static void settle(int64_t now)
{
    for (int i = 0; i < NWIN; i++) {
        struct win *w = &wins[i];
        if (!w->xw || !w->settle || w->popup || now - w->asked < 150)
            continue;
        w->settle = 0;
        if (!w->mapped || w->state == BK_STATE_MINIMIZED)
            continue;
        xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(x, xcb_get_geometry(x, w->xw), 0);
        xcb_translate_coordinates_reply_t *t =
            xcb_translate_coordinates_reply(x, xcb_translate_coordinates(x, w->xw, scr->root, 0, 0), 0);
        if (g && t && (t->dst_x != w->at[0] || t->dst_y != w->at[1] || g->width != w->at[2] || g->height != w->at[3])) {
            int32_t a[4] = { t->dst_x, t->dst_y, g->width, g->height };
            memcpy(w->at, a, sizeof a);
            tell(BKM_CONFIGURE, w->id, 0, a[0], a[1], a[2], a[3], 0);
        }
        free(g);
        free(t);
    }
}

static int settling(void)
{
    for (int i = 0; i < NWIN; i++)
        if (wins[i].xw && wins[i].settle)
            return 1;
    return 0;
}

/* _NET_WORKAREA (of the current desktop), told NOT */
static void workarea(void)
{
    uint32_t desk = 0;
    xcb_get_property_reply_t *r =
        xcb_get_property_reply(x, xcb_get_property(x, 0, scr->root, a_cur_desk, XCB_ATOM_CARDINAL, 0, 1), 0);
    if (r && xcb_get_property_value_length(r) >= 4)
        desk = *(uint32_t *)xcb_get_property_value(r);
    free(r);
    r = xcb_get_property_reply(x, xcb_get_property(x, 0, scr->root, a_workarea, XCB_ATOM_CARDINAL, 4 * desk, 4), 0);
    int32_t a[4] = { 0, 0, 0, 0 };      /* (none: 0 0 0 0, the whole screen) */
    if (r && xcb_get_property_value_length(r) >= 16) {
        uint32_t *v = xcb_get_property_value(r);
        a[0] = (int32_t)v[0], a[1] = (int32_t)v[1], a[2] = (int32_t)(v[0] + v[2]), a[3] = (int32_t)(v[1] + v[3]);
    }
    free(r);
    tell(BKM_WORKAREA, 0, 0, a[0], a[1], a[2], a[3], 0);
}

/* the pointer to x y on the screen: Panorama's state socket if it answers, else X's warp */
static void warp(int32_t px, int32_t py)
{
    const char *path = getenv("PANORAMA_STATE");
    if (path && *path && strlen(path) < sizeof ((struct sockaddr_un *)0)->sun_path) {
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un a = { AF_UNIX, { 0 } };
        strcpy(a.sun_path, path);
        char line[64];
        int n = snprintf(line, sizeof line, "pointer warp %d %d\n", px, py);
        int ok = s >= 0 && connect(s, (struct sockaddr *)&a, sizeof a) == 0 && send(s, line, (size_t)n, MSG_NOSIGNAL) == n;
        if (s >= 0)
            close(s);
        if (ok)
            return;
    }
    xcb_warp_pointer(x, XCB_NONE, scr->root, 0, 0, 0, 0, (int16_t)px, (int16_t)py);
}

/* the cursor font's cursors by name (the glyph: its shape, the next its mask), made once each */
static const struct { const char *name; uint16_t glyph; } glyphs[] = {
    { "left_ptr", 68 }, { "xterm", 152 }, { "watch", 150 }, { "crosshair", 34 }, { "sb_up_arrow", 114 },
    { "bottom_right_corner", 14 }, { "bottom_left_corner", 12 }, { "sb_h_double_arrow", 108 },
    { "sb_v_double_arrow", 116 }, { "fleur", 52 }, { "circle", 24 }, { "hand2", 60 }, { "question_arrow", 92 },
};
static xcb_cursor_t cursors[sizeof glyphs / sizeof glyphs[0]];

static xcb_cursor_t cursor_named(const char *name, uint32_t len)
{
    static xcb_font_t font;
    for (size_t i = 0; i < sizeof glyphs / sizeof glyphs[0]; i++) {
        if (strlen(glyphs[i].name) != len || memcmp(glyphs[i].name, name, len))
            continue;
        if (!cursors[i]) {
            if (!font) {
                font = xcb_generate_id(x);
                xcb_open_font(x, font, 6, "cursor");
            }
            cursors[i] = xcb_generate_id(x);
            xcb_create_glyph_cursor(x, cursors[i], font, font, glyphs[i].glyph, glyphs[i].glyph + 1, 0, 0, 0, 0xFFFF,
                                    0xFFFF, 0xFFFF);
        }
        return cursors[i];
    }
    return 0;
}

static xcb_window_t focused(void)
{
    xcb_get_input_focus_reply_t *r = xcb_get_input_focus_reply(x, xcb_get_input_focus(x), 0);
    xcb_window_t f = r ? r->focus : XCB_NONE;
    free(r);
    return f;
}

/* a window manager there (EWMH's _NET_SUPPORTING_WM_CHECK on the root) */
static int wm_present(void)
{
    xcb_get_property_reply_t *r =
        xcb_get_property_reply(x, xcb_get_property(x, 0, scr->root, atom("_NET_SUPPORTING_WM_CHECK"), XCB_ATOM_WINDOW, 0, 1), 0);
    int yes = r && xcb_get_property_value_length(r) >= 4;
    free(r);
    return yes;
}

/* ---- the host's file chooser (BKM_FILEDIALOG): a program run as a child, its answer on its stdout; tried in
   turn: $NOT_FILE_CHOOSER, not-portal (the desktop portal, 0122: beside this program, or $NOT_PORTAL_BIN;
   NOT_PORTAL=0: not tried), zenity, kdialog (one missing, or refusing its options: the next; none: kind 2,
   comdlg32's own dialog). $NOT_FILE_CHOOSER's contract: argv[1] open, open-multiple or save, then the title,
   the directory, the name proposed, then the filters, each "Name|*.txt *.log", the one first shown first;
   the paths chosen on stdout, one a line; exit 0 chosen, 1 cancelled, anything else: no chooser here;
   $NOT_PARENT_WINDOW the owner's X window (0x...), when it has one. Whichever runs, its window is made the
   owner's transient (WM_TRANSIENT_FOR, found by _NET_WM_PID) so the host's window manager keeps it over it ---- */

static struct {
    uint64_t cookie;                    /* 0: none asked */
    int kind, flags, index, tried;      /* kind 0 open, 1 save, 2 a folder; tried: the programs gone through */
    char req[BKM_MAX];                  /* the request's body (title, directory, name, filters) */
    uint32_t reqlen;
    pid_t pid;
    xcb_window_t parent;                /* the owner's X window (0: none): the chooser's window made its transient */
    int fd;                             /* its stdout */
    char out[BKM_MAX - sizeof(struct bkmsg)];
    uint32_t outlen;
} ch = { .fd = -1 };

static xcb_atom_t a_net_pid;
static struct win *win_of_xw(xcb_window_t xw);

/* the root's events: its properties always, its children made while a chooser runs (to find its window) */
static void root_watch(int children)
{
    uint32_t rm = XCB_EVENT_MASK_PROPERTY_CHANGE | (children ? XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY : 0);
    xcb_change_window_attributes(x, scr->root, XCB_CW_EVENT_MASK, &rm);
}

/* pid the chooser's, or one of its children's (a custom one runs through sh) */
static int chooser_pid(pid_t pid)
{
    for (int n = 0; pid > 1 && n < 6; n++) {
        if (pid == ch.pid)
            return 1;
        char path[64], buf[512];
        snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        ssize_t k = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
        if (fd >= 0)
            close(fd);
        if (k <= 0)
            return 0;
        buf[k] = 0;
        char *p = strrchr(buf, ')');    /* (after the name: state, then the parent) */
        if (!p || sscanf(p + 1, " %*c %d", &pid) != 1)
            return 0;
    }
    return 0;
}

/* a window made on the root while the chooser runs: the chooser's (by _NET_WM_PID) made the owner's transient,
   as the host's window manager then keeps it over its owner; others left alone */
static void chooser_window(xcb_window_t w, int watch)
{
    if (!ch.pid || !ch.parent || win_of_xw(w))
        return;
    xcb_get_property_reply_t *r = xcb_get_property_reply(x, xcb_get_property(x, 0, w, a_net_pid, XCB_ATOM_CARDINAL, 0, 1), 0);
    int have = r && xcb_get_property_value_length(r) == 4;
    pid_t pid = have ? (pid_t)*(uint32_t *)xcb_get_property_value(r) : 0;
    free(r);
    if (have && chooser_pid(pid)) {
        xcb_change_property(x, XCB_PROP_MODE_REPLACE, w, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 32, 1, &ch.parent);
        xcb_flush(x);
        fprintf(stderr, "not-x11: file chooser: window %#x over %#x\n", (unsigned)w, (unsigned)ch.parent);
    } else if (!have && watch) {        /* (its pid not said yet: its properties watched) */
        uint32_t m = XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(x, w, XCB_CW_EVENT_MASK, &m);
    }
}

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
    root_watch(0);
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
            if (ch.parent) {
                snprintf(args[62], sizeof args[62], "%u", (unsigned)ch.parent);
                av[na++] = "--attach", av[na++] = args[62];
            }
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
        if (!pid) {                     /* (on our X display, whatever else the session has: GTK, Qt told so; no
                                           portal: that is the D-Bus session's desktop, maybe another screen) */
            unsetenv("WAYLAND_DISPLAY");
            setenv("GDK_DEBUG", "no-portals", 1);
            setenv("GTK_USE_PORTAL", "0", 1);
            setenv("GDK_BACKEND", "x11", 1);
            setenv("QT_QPA_PLATFORM", "xcb", 1);
            if (ch.parent) {            /* (a custom chooser's: the X window to keep over) */
                char pw[24];
                snprintf(pw, sizeof pw, "0x%x", (unsigned)ch.parent);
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
        root_watch(ch.parent != 0);
        ch.outlen = 0;
        fprintf(stderr, "not-x11: file chooser: %s\n", prog);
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
        say(&r);
        return;
    }
    ch.cookie = m->id;
    struct win *o = m->owner ? win_of(m->owner) : 0;
    ch.parent = o ? o->xw : 0;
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

/* ---- the clipboard (BKM_CLIP) ---- */

static xcb_window_t clipw;              /* ours: owns CLIPBOARD for NOT, gets the host's into a property */
static xcb_atom_t a_clipboard, a_targets, a_text, a_incr, a_not_clip, a_png;
static char *clip_text, *clip_png;      /* NOT's, while we own CLIPBOARD (its image: a PNG) */
static uint32_t clip_len, clip_png_len;
static int clip_fixes;                  /* XFIXES tells the owner's changes */
static int clip_asking;                 /* what was asked of the host's owner (ASK_*) */
static int clip_incr;                   /* (its answer coming in pieces (INCR): what was asked) */
static unsigned char *incr_buf;
static uint32_t incr_len;
#define INCR_MAX (64u << 20)

static void clip_fetch(xcb_window_t owner, xcb_timestamp_t t);

static void clip_init(void)
{
    a_clipboard = atom("CLIPBOARD");
    a_targets = atom("TARGETS");
    a_text = atom("TEXT");
    a_incr = atom("INCR");
    a_not_clip = atom("NOT_CLIPBOARD");
    a_png = atom("image/png");
    clipw = xcb_generate_id(x);
    uint32_t ev = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(x, 0, clipw, scr->root, -10, -10, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, 0, XCB_CW_EVENT_MASK, &ev);
    const xcb_query_extension_reply_t *e = xcb_get_extension_data(x, &xcb_xfixes_id);
    if (e && e->present) {
        xcb_xfixes_query_version_reply_t *v = xcb_xfixes_query_version_reply(x, xcb_xfixes_query_version(x, 5, 0), 0);
        clip_fixes = v != 0;
        free(v);
        if (clip_fixes)
            xcb_xfixes_select_selection_input(x, clipw, a_clipboard, XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER |
                                              XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_WINDOW_DESTROY |
                                              XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_CLIENT_CLOSE);
    }
    xcb_get_selection_owner_reply_t *o = xcb_get_selection_owner_reply(x, xcb_get_selection_owner(x, a_clipboard), 0);
    if (o)                              /* (what the host's clipboard has now: NOT's from the start) */
        clip_fetch(o->owner, XCB_CURRENT_TIME);
    free(o);
}

/* NOT's clipboard: its text (kind 1, the fd's), its image (kind 2: a PNG; a[1]: with the text, not instead), or
   nothing any more (kind 0) */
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
    if (clip_text || clip_png)
        xcb_set_selection_owner(x, clipw, a_clipboard, XCB_CURRENT_TIME);
    else {
        xcb_get_selection_owner_reply_t *o = xcb_get_selection_owner_reply(x, xcb_get_selection_owner(x, a_clipboard), 0);
        if (o && o->owner == clipw)
            xcb_set_selection_owner(x, XCB_NONE, a_clipboard, XCB_CURRENT_TIME);
        free(o);
    }
}

/* a host program asks for ours */
static void clip_request(const xcb_selection_request_event_t *r)
{
    xcb_selection_notify_event_t n = { XCB_SELECTION_NOTIFY, 0, 0, r->time, r->requestor, r->selection, r->target,
                                       r->property ? r->property : r->target };
    uint32_t max = xcb_get_maximum_request_length(x) * 4u - 64;
    if (r->selection != a_clipboard || (!clip_text && !clip_png) || r->owner != clipw)
        n.property = XCB_NONE;
    else if (r->target == a_targets) {
        xcb_atom_t t[5];
        int k = 0;
        t[k++] = a_targets;
        if (clip_text)
            t[k++] = a_utf8, t[k++] = XCB_ATOM_STRING, t[k++] = a_text;
        if (clip_png)
            t[k++] = a_png;
        xcb_change_property(x, XCB_PROP_MODE_REPLACE, r->requestor, n.property, XCB_ATOM_ATOM, 32, (uint32_t)k, t);
    } else if (r->target == a_png && clip_png && clip_png_len <= max)
        xcb_change_property(x, XCB_PROP_MODE_REPLACE, r->requestor, n.property, a_png, 8, clip_png_len, clip_png);
    else if (!clip_text)
        n.property = XCB_NONE;
    else if ((r->target == a_utf8 || r->target == a_text) && clip_len <= max)
        xcb_change_property(x, XCB_PROP_MODE_REPLACE, r->requestor, n.property, a_utf8, 8, clip_len, clip_text);
    else if (r->target == XCB_ATOM_STRING && clip_len <= max) {
        char *l = malloc(clip_len + 1);         /* (Latin-1: what it can't hold, '?') */
        uint32_t k = 0;
        const unsigned char *p = (const unsigned char *)clip_text, *end = p + clip_len;
        while (l && p < end) {
            uint32_t ch = *p++;
            if (ch >= 0xC0) {
                int more = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
                ch &= 0x3Fu >> more;
                while (more-- && p < end && (*p & 0xC0) == 0x80)
                    ch = ch << 6 | (*p++ & 0x3F);
            }
            l[k++] = ch < 0x100 ? (char)ch : '?';
        }
        if (l)
            xcb_change_property(x, XCB_PROP_MODE_REPLACE, r->requestor, n.property, XCB_ATOM_STRING, 8, k, l);
        else
            n.property = XCB_NONE;
        free(l);
    } else
        n.property = XCB_NONE;
    xcb_send_event(x, 0, r->requestor, 0, (const char *)&n);
}

/* ---- the host's clipboard to NOT: its owner's TARGETS asked first, then its text (UTF8_STRING, else STRING),
   then its image (image/png), each answer whole or in INCR's pieces ---- */

enum { ASK_NONE, ASK_UTF8, ASK_STRING, ASK_TARGETS, ASK_PNG };
static int host_png;                    /* (its TARGETS have image/png) */
static int text_sent;                   /* (its text went to NOT: the image with it) */
static xcb_timestamp_t ask_time;

static void ask(int what)
{
    clip_asking = what;
    if (what)
        xcb_convert_selection(x, clipw, a_clipboard, what == ASK_UTF8 ? a_utf8 : what == ASK_STRING ? XCB_ATOM_STRING
                              : what == ASK_TARGETS ? a_targets : a_png, a_not_clip, ask_time);
}

/* the host's owner changed: what it has asked for */
static void clip_fetch(xcb_window_t owner, xcb_timestamp_t t)
{
    if (owner == clipw || owner == XCB_NONE)
        return;
    clip_incr = 0, host_png = 0, text_sent = 0, ask_time = t;
    free(incr_buf);
    incr_buf = 0, incr_len = 0;
    ask(ASK_TARGETS);
}

/* an answer (what: ASK_*) whole: to NOT, and the next asked */
static void clip_received(int what, const unsigned char *v, uint32_t len)
{
    if (what == ASK_PNG) {
        int fd = memfd_create("not-x11-clip", MFD_CLOEXEC);
        if (fd >= 0 && write(fd, v, len) == (ssize_t)len) {
            struct bkmsg m = { BKM_CLIP, 0, 0, 0, { (int32_t)len, text_sent, 0, 0 }, 2, 0 };
            say_fd(&m, fd);
        }
        if (fd >= 0)
            close(fd);
        ask(ASK_NONE);
        return;
    }
    int latin1 = what == ASK_STRING;
    char *u = malloc((size_t)len * 2 + 1);
    uint32_t k = 0;
    for (uint32_t i = 0; u && i < len; i++) {
        if (latin1 && v[i] >= 0x80)
            u[k++] = (char)(0xC0 | v[i] >> 6), u[k++] = (char)(0x80 | (v[i] & 0x3F));
        else
            u[k++] = (char)v[i];
    }
    int fd = u ? memfd_create("not-x11-clip", MFD_CLOEXEC) : -1;
    if (fd >= 0 && write(fd, u, k) == (ssize_t)k) {
        struct bkmsg m = { BKM_CLIP, 0, 0, 0, { (int32_t)k, 0, 0, 0 }, 1, 0 };
        say_fd(&m, fd);
        text_sent = 1;
    }
    if (fd >= 0)
        close(fd);
    free(u);
    ask(host_png ? ASK_PNG : ASK_NONE);
}

/* its answer (SelectionNotify) */
static void clip_got(const xcb_selection_notify_event_t *n)
{
    if (n->requestor != clipw || n->selection != a_clipboard || !clip_asking)
        return;
    int what = clip_asking;
    if (n->property == XCB_NONE) {      /* (refused: the next way) */
        ask(what == ASK_TARGETS || what == ASK_UTF8 ? what == ASK_TARGETS ? ASK_UTF8 : ASK_STRING
            : what == ASK_STRING && host_png ? ASK_PNG : ASK_NONE);
        return;
    }
    xcb_get_property_reply_t *p = xcb_get_property_reply(x, xcb_get_property(x, 1, clipw, a_not_clip, XCB_GET_PROPERTY_TYPE_ANY,
                                                                           0, INCR_MAX >> 2), 0);
    xcb_flush(x);
    if (!p) {
        ask(ASK_NONE);
        return;
    }
    if (what == ASK_TARGETS) {
        const xcb_atom_t *t = p->format == 32 ? xcb_get_property_value(p) : 0;
        int nt = t ? xcb_get_property_value_length(p) / 4 : 0, text = 0;
        for (int i = 0; i < nt; i++) {
            text |= t[i] == a_utf8 || t[i] == XCB_ATOM_STRING || t[i] == a_text;
            host_png |= t[i] == a_png;
        }
        free(p);
        ask(text || !nt ? ASK_UTF8 : host_png ? ASK_PNG : ASK_NONE);
        return;
    }
    if (p->type == a_incr) {            /* (in pieces: the property deleted (above) asks for the first) */
        clip_incr = what;
        free(incr_buf);
        incr_buf = 0, incr_len = 0;
        free(p);
        return;
    }
    if (p->format == 8)
        clip_received(what, xcb_get_property_value(p), (uint32_t)xcb_get_property_value_length(p));
    else
        ask(ASK_NONE);
    free(p);
}

/* an INCR transfer's piece (the property's new value on our window): kept; an empty one: the end */
static void clip_incr_piece(void)
{
    xcb_get_property_reply_t *p = xcb_get_property_reply(x, xcb_get_property(x, 1, clipw, a_not_clip, XCB_GET_PROPERTY_TYPE_ANY,
                                                                           0, INCR_MAX >> 2), 0);
    xcb_flush(x);                       /* (deleted: the owner's next piece) */
    if (!p)
        return;
    uint32_t n = p->format == 8 ? (uint32_t)xcb_get_property_value_length(p) : 0;
    if (!n) {
        int what = clip_incr;
        clip_incr = 0;
        if (incr_buf)
            clip_received(what, incr_buf, incr_len);
        else
            ask(ASK_NONE);
        free(incr_buf);
        incr_buf = 0, incr_len = 0;
    } else if (incr_len + n <= INCR_MAX) {
        unsigned char *b = realloc(incr_buf, incr_len + n);
        if (b) {
            memcpy(b + incr_len, xcb_get_property_value(p), n);
            incr_buf = b, incr_len += n;
        }
    } else if (incr_buf) {              /* (too much: dropped, the rest taken and thrown away) */
        free(incr_buf);
        incr_buf = 0, incr_len = 0;
        fprintf(stderr, "not-x11: the host's clipboard: over %u MB, not taken\n", INCR_MAX >> 20);
    }
    free(p);
}

static void handle(const struct bkmsg *m, const char *data, int fd)
{
    struct win *w = m->type == BKM_CREATE ? 0 : win_of(m->id);
    switch (m->type) {
    case BKM_CREATE:
        create(m);
        break;
    case BKM_DESTROY:
        if (w) {
            unbuffer(w);
            xcb_free_gc(x, w->gc);
            xcb_destroy_window(x, w->xw);
            memset(w, 0, sizeof *w);
        }
        break;
    case BKM_CONFIGURE:
        if (w) {
            memcpy(w->at, m->a, sizeof w->at);
            w->asked = now_ms();
            uint32_t v[4] = { (uint32_t)m->a[0], (uint32_t)m->a[1], (uint32_t)(m->a[2] > 0 ? m->a[2] : 1),
                              (uint32_t)(m->a[3] > 0 ? m->a[3] : 1) };
            xcb_configure_window(x, w->xw, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH |
                                 XCB_CONFIG_WINDOW_HEIGHT, v);
        }
        break;
    case BKM_SHOW:
        if (w) {
            w->mapped = m->kind != 0;
            if (m->kind && w->state == BK_STATE_MINIMIZED)
                iconic_hint(w, 1);      /* (mapped iconic: ICCCM's initial state) */
            if (m->kind)
                xcb_map_window(x, w->xw);
            else
                xcb_unmap_window(x, w->xw);
        }
        break;
    case BKM_TITLE:
        if (w) {
            xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, a_net_wm_name, a_utf8, 8, m->len, data);
            xcb_change_property(x, XCB_PROP_MODE_REPLACE, w->xw, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, m->len, data);
        }
        break;
    case BKM_BUFFER:
        if (w && fd >= 0 && m->a[2] > 0 && m->a[3] > 0) {
            unbuffer(w);
            w->w = m->a[2];
            w->h = m->a[3];
            void *p = mmap(0, (size_t)w->w * (size_t)w->h * 4, PROT_READ, MAP_SHARED, fd, 0);
            w->px = p == MAP_FAILED ? 0 : p;
            if (shm) {
                w->seg = xcb_generate_id(x);
                xcb_shm_attach_fd(x, w->seg, fd, 1);    /* (xcb sends the fd and closes it) */
                fd = -1;
            }
        }
        break;
    case BKM_STATE:
        if (w && !w->popup)
            set_state(w, m->kind);
        break;
    case BKM_SHAPE:                     /* (the bounding shape: the rectangles; none: unshaped) */
        if (w) {
            const xcb_query_extension_reply_t *e = xcb_get_extension_data(x, &xcb_shape_id);
            if (!e || !e->present)
                break;
            uint32_t n = m->len / 16;
            if (!n) {
                xcb_shape_mask(x, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_BOUNDING, w->xw, 0, 0, XCB_NONE);
                break;
            }
            xcb_rectangle_t *xr = calloc(n, sizeof *xr);
            if (!xr)
                break;
            for (uint32_t i = 0; i < n; i++) {
                const int32_t *r = (const int32_t *)(data + i * 16);
                int32_t wd = r[2] - r[0], ht = r[3] - r[1];
                xr[i] = (xcb_rectangle_t){ (int16_t)r[0], (int16_t)r[1], (uint16_t)(wd > 0 ? wd : 0), (uint16_t)(ht > 0 ? ht : 0) };
            }
            xcb_shape_rectangles(x, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_BOUNDING, XCB_CLIP_ORDERING_UNSORTED, w->xw, 0, 0, n, xr);
            free(xr);
        }
        break;
    case BKM_ABOVE:
        if (w && !w->popup && w->above != (m->kind != 0)) {
            w->above = m->kind != 0;
            net_state(w, w->above, a_above, 0);
        }
        break;
    case BKM_WARP:
        warp(m->a[0], m->a[1]);
        break;
    case BKM_CURSOR:
        if (w) {
            xcb_cursor_t cu = cursor_named(data, m->len);
            if (cu)
                xcb_change_window_attributes(x, w->xw, XCB_CW_CURSOR, &cu);
        }
        break;
    case BKM_FOCUS:                     /* (win32k activated it: asked of the manager, EWMH's way; none: X's) */
        if (w && !w->popup && w->mapped && focused() != w->xw) {
            xcb_client_message_event_t e;
            memset(&e, 0, sizeof e);
            e.response_type = XCB_CLIENT_MESSAGE;
            e.format = 32;
            e.window = w->xw;
            e.type = a_active;
            e.data.data32[0] = 1;       /* (an application's request) */
            e.data.data32[1] = XCB_CURRENT_TIME;
            xcb_send_event(x, 0, scr->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                           (const char *)&e);
            if (!wm_present())
                xcb_set_input_focus(x, XCB_INPUT_FOCUS_POINTER_ROOT, w->xw, XCB_CURRENT_TIME);
        }
        break;
    case BKM_PRESENT:
        if (w)
            put(w, m->a[0], m->a[1], m->a[2], m->a[3]);
        break;
    case BKM_FILEDIALOG:
        chooser_ask(m, data);
        break;
    case BKM_CLIP:
        clip_offer(m, fd);
        break;
    case BKM_SYNC: {
        free(xcb_get_input_focus_reply(x, xcb_get_input_focus(x), 0));     /* (a round trip: all before is done) */
        struct bkmsg r = { BKM_SYNC, 0, m->id, 0, { 0, 0, 0, 0 }, 0, 0 };
        say(&r);
        break;
    }
    }
    if (fd >= 0)
        close(fd);
}

/* one message from NOT (and its fd, if any); 0: NOT gone */
static int receive(void)
{
    static char buf[BKM_MAX];
    struct bkmsg m;
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    struct iovec v = { &m, sizeof m };
    struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
    ssize_t n = recvmsg(sock, &h, MSG_CMSG_CLOEXEC);
    if (n <= 0)
        return 0;
    int fd = -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(c), sizeof fd);
    if ((size_t)n < sizeof m && recv(sock, (char *)&m + n, sizeof m - (size_t)n, MSG_WAITALL) != (ssize_t)(sizeof m - (size_t)n))
        return 0;
    if (m.len > sizeof buf || (m.len && recv(sock, buf, m.len, MSG_WAITALL) != (ssize_t)m.len))
        return 0;
    handle(&m, buf, fd);
    return 1;
}

/* the keyboard's map: keycode -> keysyms (XKB's core form: group 1 levels 1 2, group 2 levels 1 2, then the
   further levels and groups); the group active (XKB's, key events' state bits 13-14) */
static xcb_keysym_t *keysyms;
static int min_keycode, keysyms_per, kb_group;
static int xkb_event = -1;
/* XKB's symbols, per key and group (GetMap's KeySyms: the core mapping keeps only four of a key's, so a second
   group's AltGr level is lost there): xk_at[keycode] the key's first in xk_syms, its width and groups */
static xcb_keysym_t *xk_syms;
static uint32_t xk_at[256];
static uint8_t xk_width[256], xk_groups[256];
static void xkb_syms_load(void);

static void keymap_load(void)
{
    xkb_syms_load();
    free(keysyms);
    keysyms = 0;
    const xcb_setup_t *su = xcb_get_setup(x);
    min_keycode = su->min_keycode;
    xcb_get_keyboard_mapping_reply_t *r = xcb_get_keyboard_mapping_reply(
        x, xcb_get_keyboard_mapping(x, su->min_keycode, (uint8_t)(su->max_keycode - su->min_keycode + 1)), 0);
    if (!r)
        return;
    int n = xcb_get_keyboard_mapping_keysyms_length(r);
    keysyms = malloc((size_t)n * sizeof *keysyms);
    if (keysyms)
        memcpy(keysyms, xcb_get_keyboard_mapping_keysyms(r), (size_t)n * sizeof *keysyms);
    keysyms_per = r->keysyms_per_keycode;
    free(r);
}

static xcb_keysym_t keysym_at(xcb_keycode_t k, int group, int level)
{
    if (xk_syms) {                      /* (XKB's: a level the key has not: the one below, as a two-level key's) */
        int ng = xk_groups[k], wd = xk_width[k];
        if (!ng || !wd)
            return 0;
        xcb_keysym_t *e = xk_syms + xk_at[k] + (size_t)(group % ng) * (size_t)wd;
        if (level >= 2 && (level >= wd || !e[level]))
            level -= 2;
        if (level >= wd || !e[level])
            level = 0;
        return e[level];
    }
    if (!keysyms || k < min_keycode || keysyms_per < 1)
        return 0;
    xcb_keysym_t *e = keysyms + (size_t)(k - min_keycode) * (size_t)keysyms_per;
    int at = group < 2 ? group * 2 : 8 + (group - 2) * 4;
    if (group && (at >= keysyms_per || !e[at]))
        group = 0, at = 0;              /* (a key the group has not: group 1's, as XKB wraps) */
    if (level >= 2) {                   /* (AltGr's levels: groups 1 2 at 4 5, 6 7) */
        int a3 = group < 2 ? 4 + group * 2 : at + 2;
        if (a3 < keysyms_per && e[a3])
            return level == 3 && a3 + 1 < keysyms_per && e[a3 + 1] ? e[a3 + 1] : e[a3];
        level -= 2;                     /* (a key without them: its own, as a two-level key) */
    }
    return level && at + 1 < keysyms_per && e[at + 1] ? e[at + 1] : e[at];
}

static xcb_keysym_t keysym_of(xcb_keycode_t k, int level)
{
    return keysym_at(k, kb_group, level);
}

/* a key's virtual-key code by its place (the PC scan code: evdev's keycode less 8), US English's: for a key
   whose symbol has none (Cyrillic's, Greek's letters: Windows' layouts give them the US places' codes too) */
static uint32_t vk_by_scan(uint32_t sc)
{
    static const char row[] = "QWERTYUIOP\0\0\0\0ASDFGHJKL\0\0\0\0\0ZXCVBNM";
    if (sc >= 0x02 && sc <= 0x0B)
        return sc == 0x0B ? '0' : '1' + (sc - 0x02);
    if (sc >= 0x10 && sc <= 0x32 && row[sc - 0x10])
        return (uint8_t)row[sc - 0x10];
    static const struct { uint8_t sc, vk; } p[] = { { 0x0C, 0xBD }, { 0x0D, 0xBB }, { 0x1A, 0xDB }, { 0x1B, 0xDD },
        { 0x27, 0xBA }, { 0x28, 0xDE }, { 0x29, 0xC0 }, { 0x2B, 0xDC }, { 0x33, 0xBC }, { 0x34, 0xBE }, { 0x35, 0xBF },
        { 0x56, 0xE2 } };
    for (unsigned i = 0; i < sizeof p / sizeof p[0]; i++)
        if (p[i].sc == sc)
            return p[i].vk;
    return 0;
}

/* ---- XKB, spoken by hand (no xcb-xkb where NOT's helper is built): UseExtension (key events' state then
   carries the group), StateNotify (the group switched: the host's layout switch), NewKeyboardNotify and
   MapNotify (the keymap changed: setxkbmap's, xmodmap's); _XKB_RULES_NAMES, the root's: the layouts' and variants' names, told NOT (BKM_LAYOUT) ---- */
/* the X server's Xft.dpi (the root's RESOURCE_MANAGER: the desktop's DPI for X programs) into look_xft_dpi; 1 if it
   changed */
static int xft_dpi(void)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(x, xcb_get_property(x, 0, scr->root, XCB_ATOM_RESOURCE_MANAGER,
                                                                             XCB_ATOM_STRING, 0, 65536), 0);
    int d = 0;
    if (r) {
        int n = xcb_get_property_value_length(r);
        char *s = malloc((size_t)n + 1);
        if (s) {
            memcpy(s, xcb_get_property_value(r), (size_t)n);
            s[n] = 0;
            char *at = strstr(s, "Xft.dpi:");
            if (at && (at == s || at[-1] == '\n')) {
                double v = atof(at + 8);
                if (v >= 48 && v <= 480)
                    d = (int)(v + .5);
            }
            free(s);
        }
        free(r);
    }
    if (d == look_xft_dpi)
        return 0;
    look_xft_dpi = d;
    return 1;
}

static xcb_extension_t xkb_id = { "XKEYBOARD", 0 };
static xcb_atom_t a_xkb_names;

static unsigned xkb_request(uint8_t minor, void *req, size_t n, int isvoid)
{
    struct iovec v[3];
    v[2].iov_base = req;
    v[2].iov_len = n;
    xcb_protocol_request_t pr = { 1, &xkb_id, minor, (uint8_t)isvoid };
    return xcb_send_request(x, isvoid ? 0 : XCB_REQUEST_CHECKED, v + 2, &pr);
}

static uint32_t vk_of(xcb_keysym_t ks);
static uint32_t char_of(xcb_keysym_t ks);

/* the active group's typing keys to NOT (BKM_KEYMAP, before BKM_LAYOUT: ToUnicode, VkKeyScan, MapVirtualKey):
   the main block's keys and the 102nd, by their places (evdev's keycode less 8) */
static void keymap_tell(void)
{
    uint8_t body[64 * 20];
    uint32_t n = 0;
    for (uint32_t sc = 2; sc <= 0x56 && n + 20 <= sizeof body && keysyms; sc++) {
        if (sc > 53 && sc != 0x56)
            continue;
        xcb_keycode_t kc = (xcb_keycode_t)(sc + 8);
        uint32_t vk = vk_of(keysym_at(kc, kb_group, 0)), ch[4];
        if (!vk)
            vk = vk_by_scan(sc);
        for (int l = 0; l < 4; l++)
            ch[l] = char_of(keysym_at(kc, kb_group, l));
        if (!vk || ch[0] <= 0x20)
            continue;
        if (ch[2] == ch[0] && ch[3] == ch[1])
            ch[2] = ch[3] = 0;          /* (no AltGr level: keysym_at gave its own) */
        memset(body + n, 0, 20);
        body[n] = (uint8_t)sc, body[n + 1] = (uint8_t)vk;
        memcpy(body + n + 4, ch, 16);
        n += 20;
    }
    struct bkmsg m = { BKM_KEYMAP, n, 0, 0, { 0, 0, 0, 0 }, 0, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { body, n } };
    struct msghdr h = { 0, 0, v, 2, 0, 0, 0 };
    if (sendmsg(sock, &h, MSG_NOSIGNAL) != (ssize_t)(sizeof m + n))
        exit(0);
}

/* the layouts' names to NOT: "us,de\n,nodeadkeys" (the property's third and fourth strings), the group */
static void layout_tell(void)
{
    keymap_tell();
    char body[512];
    size_t n = 0;
    xcb_get_property_reply_t *r = a_xkb_names ? xcb_get_property_reply(x, xcb_get_property(x, 0, scr->root,
        a_xkb_names, XCB_ATOM_STRING, 0, 256), 0) : 0;
    if (r && r->format == 8) {
        const char *v = xcb_get_property_value(r), *e = v + xcb_get_property_value_length(r);
        for (int field = 0; v < e && field < 4; field++) {      /* rules, model, layout, variant */
            size_t l = strnlen(v, (size_t)(e - v));
            if (field >= 2 && n + l + 1 < sizeof body) {
                memcpy(body + n, v, l);
                n += l;
                if (field == 2)
                    body[n++] = '\n';
            }
            v += l + 1;
        }
    }
    free(r);
    if (!n)                             /* (none told: XKB's default) */
        n = (size_t)snprintf(body, sizeof body, "us\n");
    struct bkmsg m = { BKM_LAYOUT, (uint32_t)n, 0, 0, { 0, 0, 0, 0 }, kb_group, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { body, n } };
    struct msghdr h = { 0, 0, v, 2, 0, 0, 0 };
    if (sendmsg(sock, &h, MSG_NOSIGNAL) != (ssize_t)(sizeof m + n))
        exit(0);
}

static void xkb_init(void)
{
    const xcb_query_extension_reply_t *q = xcb_get_extension_data(x, &xkb_id);
    a_xkb_names = atom("_XKB_RULES_NAMES");
    if (!q || !q->present)
        return;
    uint8_t use[8] = { 0, 0, 0, 0, 1, 0, 0, 0 };                /* UseExtension 1.0 */
    void *r = xcb_wait_for_reply(x, xkb_request(0, use, sizeof use, 0), 0);
    int ok = r && ((uint8_t *)r)[1];
    free(r);
    if (!ok)
        return;
    xkb_event = q->first_event;
    uint16_t sel[6] = { 0x100, 7, 0, 7, 0xFF, 0xFF };           /* SelectEvents: the core keyboard's
                                                                   NewKeyboardNotify, MapNotify, StateNotify */
    uint8_t req[16] = { 0 };
    memcpy(req + 4, sel, sizeof sel);
    xkb_request(1, req, sizeof req, 1);
    uint8_t gs[8] = { 0, 0, 0, 0, 0, 1, 0, 0 };                 /* GetState: its group */
    r = xcb_wait_for_reply(x, xkb_request(4, gs, sizeof gs, 0), 0);
    if (r)
        kb_group = ((uint8_t *)r)[12] & 3;
    free(r);
    keymap_load();                      /* (XKB's symbols now) */
}

/* GetMap, the KeySyms part: each key's groups and levels (KeySymMap: ktIndex[4], groupInfo, width, nSyms, the
   symbols group by group) */
static void xkb_syms_load(void)
{
    free(xk_syms);
    xk_syms = 0;
    if (xkb_event < 0)
        return;
    uint8_t req[28] = { 0 };
    uint16_t dev = 0x100, full = 2;     /* (the core keyboard; XkbKeySymsMask) */
    memcpy(req + 4, &dev, 2);
    memcpy(req + 6, &full, 2);
    uint8_t *r = xcb_wait_for_reply(x, xkb_request(8, req, sizeof req, 0), 0);
    if (!r)
        return;
    uint32_t len = 32 + 4 * *(uint32_t *)(r + 4);
    uint16_t total;
    memcpy(&total, r + 18, 2);
    int first = r[17], n = r[20];
    xcb_keysym_t *syms = calloc(total ? total : 1, sizeof *syms);
    uint32_t at = 40, k = 0;
    memset(xk_groups, 0, sizeof xk_groups);
    for (int i = 0; syms && i < n && at + 8 <= len; i++) {
        int kc = first + i;
        uint16_t ns;
        memcpy(&ns, r + at + 6, 2);
        if (at + 8 + 4u * ns > len || k + ns > total)
            break;
        if (kc < 256) {
            xk_at[kc] = k, xk_width[kc] = r[at + 5], xk_groups[kc] = r[at + 4] & 0xF;
            if (xk_width[kc] * xk_groups[kc] > ns)
                xk_groups[kc] = 0;
        }
        memcpy(syms + k, r + at + 8, 4u * ns);
        k += ns;
        at += 8 + 4u * ns;
    }
    free(r);
    xk_syms = syms;
}

/* an XKB event: 0 not one */
static int xkb_event_take(xcb_generic_event_t *e)
{
    if (xkb_event < 0 || (e->response_type & 0x7F) != xkb_event)
        return 0;
    uint8_t t = ((uint8_t *)e)[1];
    if (t == 2) {                       /* StateNotify: the group */
        int g = ((uint8_t *)e)[13] & 3;
        if (g != kb_group) {
            kb_group = g;
            layout_tell();
        }
    } else if (t == 0 || t == 1)        /* NewKeyboardNotify (setxkbmap's), MapNotify */
        keymap_load();
    return 1;
}

/* an X keysym (the unshifted one) -> Windows' virtual-key code; 0: none */
static uint32_t vk_of(xcb_keysym_t ks)
{
    if (ks >= 'a' && ks <= 'z')
        return ks - 'a' + 'A';
    if ((ks >= '0' && ks <= '9') || ks == ' ')
        return ks;
    if (ks >= 0xffbe && ks <= 0xffc9)
        return 0x70 + (ks - 0xffbe);            /* F1..F12 */
    switch (ks) {
    case 0xff08: return 0x08;                   /* BackSpace */
    case 0xff09: return 0x09;                   /* Tab */
    case 0xff0d: case 0xff8d: return 0x0D;      /* Return, KP_Enter */
    case 0xff1b: return 0x1B;                   /* Escape */
    case 0xff50: return 0x24;                   /* Home */
    case 0xff51: return 0x25;                   /* Left */
    case 0xff52: return 0x26;
    case 0xff53: return 0x27;
    case 0xff54: return 0x28;                   /* Down */
    case 0xff55: return 0x21;                   /* Prior */
    case 0xff56: return 0x22;                   /* Next */
    case 0xff57: return 0x23;                   /* End */
    case 0xff63: return 0x2D;                   /* Insert */
    case 0xffff: return 0x2E;                   /* Delete */
    case 0xffe1: case 0xffe2: return 0x10;      /* Shift */
    case 0xffe3: case 0xffe4: return 0x11;      /* Control */
    case 0xffe9: case 0xffea: case 0xfe03: return 0x12;     /* Alt, AltGr */
    case 0xffe5: return 0x14;                   /* Caps_Lock */
    case '-': return 0xBD;
    case '=': return 0xBB;
    case ',': return 0xBC;
    case '.': return 0xBE;
    case '/': return 0xBF;
    case ';': return 0xBA;
    case '\'': return 0xDE;
    case '[': return 0xDB;
    case ']': return 0xDD;
    case '\\': return 0xDC;
    case '`': return 0xC0;
    }
    return 0;
}

/* the character a keysym types (Latin-1, the legacy ones (keysyms.h: Cyrillic's, Greek's...), Unicode's
   0x01xxxxxx, the few control keys) */
static uint32_t char_of(xcb_keysym_t ks)
{
    if ((ks >= 0x20 && ks <= 0x7e) || (ks >= 0xa0 && ks <= 0xff))
        return ks;
    if ((ks & 0xff000000u) == 0x01000000u)
        return ks & 0xffffff;
    if ((ks >= 0x100 && ks <= 0xfff) || (ks >= 0x20a0 && ks <= 0x20ac)) {
        size_t lo = 0, hi = sizeof keysym_ucs / sizeof keysym_ucs[0];
        while (lo < hi) {
            size_t m = (lo + hi) / 2;
            if (keysym_ucs[m].ks == ks)
                return keysym_ucs[m].uc;
            if (keysym_ucs[m].ks < ks)
                lo = m + 1;
            else
                hi = m;
        }
        return 0;
    }
    switch (ks) {
    case 0xff08: return 8;
    case 0xff09: return 9;
    case 0xff0d: case 0xff8d: return 13;
    case 0xff1b: return 27;
    }
    return 0;
}

static struct win *win_of_xw(xcb_window_t xw)
{
    for (int i = 0; i < NWIN; i++)
        if (wins[i].xw && wins[i].xw == xw)
            return &wins[i];
    return 0;
}

static void tell(uint32_t type, uint64_t id, uint64_t owner, int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t kind)
{
    struct bkmsg m = { type, 0, id, owner, { a0, a1, a2, a3 }, kind, type == BKM_POINTER ? (int32_t)(now_ms() | 1) : 0 };
    say(&m);
}

static void event(xcb_generic_event_t *e)
{
    if (xkb_event_take(e))
        return;
    if ((e->response_type & 0x7F) == XCB_MAPPING_NOTIFY) {     /* (the keymap changed, XKB not there) */
        keymap_load();
        return;
    }
    const xcb_query_extension_reply_t *fx = clip_fixes ? xcb_get_extension_data(x, &xcb_xfixes_id) : 0;
    if (fx && (e->response_type & 0x7F) == fx->first_event + XCB_XFIXES_SELECTION_NOTIFY) {
        xcb_xfixes_selection_notify_event_t *s = (xcb_xfixes_selection_notify_event_t *)e;
        if (s->selection == a_clipboard)
            clip_fetch(s->owner, s->selection_timestamp);
        return;
    }
    switch (e->response_type & 0x7F) {
    case XCB_SELECTION_REQUEST:
        clip_request((xcb_selection_request_event_t *)e);
        break;
    case XCB_SELECTION_NOTIFY:
        clip_got((xcb_selection_notify_event_t *)e);
        break;
    case XCB_SELECTION_CLEAR: {         /* (ours taken: the new owner's text, if XFIXES won't tell) */
        xcb_selection_clear_event_t *c = (xcb_selection_clear_event_t *)e;
        if (c->selection == a_clipboard && c->owner == clipw) {
            free(clip_text), free(clip_png);
            clip_text = clip_png = 0;
            clip_len = clip_png_len = 0;
            if (!clip_fixes) {
                xcb_get_selection_owner_reply_t *o = xcb_get_selection_owner_reply(x, xcb_get_selection_owner(x, a_clipboard), 0);
                if (o)
                    clip_fetch(o->owner, c->time);
                free(o);
            }
        }
        break;
    }
    case XCB_EXPOSE: {
        xcb_expose_event_t *ex = (xcb_expose_event_t *)e;
        for (int i = 0; i < NWIN; i++)
            if (wins[i].xw && wins[i].xw == ex->window)
                put(&wins[i], ex->x, ex->y, ex->x + ex->width, ex->y + ex->height);
        break;
    }
    case XCB_BUTTON_PRESS:
    case XCB_BUTTON_RELEASE: {
        xcb_button_press_event_t *b = (xcb_button_press_event_t *)e;
        struct win *w = win_of_xw(b->event);
        int button = b->detail == 1 ? 1 : b->detail == 3 ? 2 : b->detail == 2 ? 3 : 0;   /* (X's 2 is the middle) */
        if (w && b->detail >= 4 && b->detail <= 7 && (e->response_type & 0x7F) == XCB_BUTTON_PRESS)
            tell(BKM_POINTER, w->id, (uint64_t)(int64_t)(b->detail == 4 || b->detail == 7 ? 120 : -120), b->event_x,
                 b->event_y, b->root_x, b->root_y, b->detail <= 5 ? BK_PTR_WHEEL : BK_PTR_HWHEEL);   /* (4 up, 5 down, 6 left, 7 right) */
        if (w && button)
            tell(BKM_POINTER, w->id, (uint64_t)button, b->event_x, b->event_y, b->root_x, b->root_y,
                 (e->response_type & 0x7F) == XCB_BUTTON_PRESS ? BK_PTR_DOWN : BK_PTR_UP);
        break;
    }
    case XCB_MOTION_NOTIFY: {
        xcb_motion_notify_event_t *mv = (xcb_motion_notify_event_t *)e;
        struct win *w = win_of_xw(mv->event);
        if (w)
            tell(BKM_POINTER, w->id, 0, mv->event_x, mv->event_y, mv->root_x, mv->root_y, BK_PTR_MOVE);
        break;
    }
    case XCB_KEY_PRESS:
    case XCB_KEY_RELEASE: {
        xcb_key_press_event_t *k = (xcb_key_press_event_t *)e;
        struct win *w = win_of_xw(k->event);
        if (xkb_event >= 0 && ((k->state >> 13) & 3) != kb_group) {  /* (a switch StateNotify has not told yet) */
            kb_group = (k->state >> 13) & 3;
            layout_tell();
        }
        uint32_t vk = vk_of(keysym_of(k->detail, 0));
        if (!vk)
            vk = vk_by_scan(k->detail >= 8 ? k->detail - 8u : 0);
        if (!w || !vk)
            break;
        int shift = (k->state & XCB_MOD_MASK_SHIFT) != 0, caps = (k->state & XCB_MOD_MASK_LOCK) != 0;
        int altgr = (k->state & XCB_MOD_MASK_5) ? 2 : 0;    /* (ISO_Level3_Shift's: Mod5) */
        uint32_t c0 = char_of(keysym_of(k->detail, altgr)), c1 = char_of(keysym_of(k->detail, altgr + 1));
        int lower = c1 && c0 != c1 && ((c0 >= 'a' && c0 <= 'z') || (c0 >= 0xDF && c0 <= 0x24F && c0 != 0xF7) ||
                    (c0 >= 0x3AC && c0 <= 0x3CE) || (c0 >= 0x430 && c0 <= 0x45F) || (c0 >= 0x491 && c0 <= 0x4FF));
        uint32_t ch = (caps && lower) ? (shift ? c0 : c1) : shift ? c1 : c0;   /* (Caps Lock: a letter's other case) */
        if (shift && !c1)
            ch = c0;
        int down = (e->response_type & 0x7F) == XCB_KEY_PRESS;
        /* (evdev's keycode less 8: the PC scan code, for the keys that matter here) */
        tell(BKM_KEY, w->id, 0, (int32_t)vk, k->detail >= 8 ? k->detail - 8 : 0, down ? (int32_t)ch : 0, 0, down);
        break;
    }
    case XCB_CLIENT_MESSAGE: {
        xcb_client_message_event_t *cm = (xcb_client_message_event_t *)e;
        struct win *w = win_of_xw(cm->window);
        if (w && cm->type == a_wm_protocols && cm->data.data32[0] == a_wm_delete)
            tell(BKM_CLOSE, w->id, 0, 0, 0, 0, 0, 0);
        break;
    }
    case XCB_CONFIGURE_NOTIFY: {        /* (the manager's, or the answer to ours: looked at once settled) */
        xcb_configure_notify_event_t *ce = (xcb_configure_notify_event_t *)e;
        struct win *w = win_of_xw(ce->window);
        if (w)
            w->settle = 1;
        break;
    }
    case XCB_CREATE_NOTIFY: {           /* (the root's children: while a chooser runs) */
        xcb_create_notify_event_t *ce = (xcb_create_notify_event_t *)e;
        if (ce->parent == scr->root)
            chooser_window(ce->window, 1);
        break;
    }
    case XCB_PROPERTY_NOTIFY: {
        xcb_property_notify_event_t *pe = (xcb_property_notify_event_t *)e;
        if (pe->window == clipw && pe->atom == a_not_clip && pe->state == XCB_PROPERTY_NEW_VALUE && clip_incr) {
            clip_incr_piece();
            break;
        }
        if (pe->atom == a_net_pid && pe->window != scr->root && !win_of_xw(pe->window)) {
            chooser_window(pe->window, 0);
            break;
        }
        if (pe->window == scr->root) {
            if (pe->atom == a_workarea || pe->atom == a_cur_desk)
                workarea();
            if (pe->atom == a_xkb_names && a_xkb_names)
                layout_tell();
            if (pe->atom == XCB_ATOM_RESOURCE_MANAGER && xft_dpi())
                look_tell(sock);
            break;
        }
        struct win *w = win_of_xw(pe->window);
        if (w && !w->popup && (pe->atom == a_state || pe->atom == a_wm_state))
            read_state(w);
        break;
    }
    case XCB_FOCUS_IN:
    case XCB_FOCUS_OUT: {               /* (the host's focus: activation; not the pointer's or a child's) */
        xcb_focus_in_event_t *fe = (xcb_focus_in_event_t *)e;
        struct win *w = win_of_xw(fe->event);
        if (!w || w->popup || fe->detail == XCB_NOTIFY_DETAIL_INFERIOR || fe->detail == XCB_NOTIFY_DETAIL_POINTER ||
            fe->mode == XCB_NOTIFY_MODE_GRAB || fe->mode == XCB_NOTIFY_MODE_UNGRAB)
            break;
        if ((e->response_type & 0x7F) == XCB_FOCUS_IN)
            tell(BKM_FOCUS, w->id, 0, 0, 0, 0, 0, 1);
        else if (!win_of_xw(focused()))     /* (to another NOT window: its FocusIn says so) */
            tell(BKM_FOCUS, w->id, 0, 0, 0, 0, 0, 0);
        break;
    }
    case XCB_MAP_NOTIFY:
    case XCB_UNMAP_NOTIFY:              /* (an iconified window: unmapped by the manager, WM_STATE says) */
        break;
    /* (focus: later) */
    }
}

int main(int argc, char **argv)
{
    signal(SIGCHLD, SIG_DFL);           /* (the file chooser's exit status: ours to wait for) */
    x = xcb_connect(argc > 1 && argv[1][0] ? argv[1] : 0, 0);
    if (xcb_connection_has_error(x)) {
        fprintf(stderr, "not-x11: no X display\n");
        return 1;
    }
    scr = xcb_setup_roots_iterator(xcb_get_setup(x)).data;
    int ok = scr->root_depth == 24;
    for (xcb_depth_iterator_t d = xcb_screen_allowed_depths_iterator(scr); ok && d.rem; xcb_depth_next(&d))
        for (xcb_visualtype_iterator_t v = xcb_depth_visuals_iterator(d.data); v.rem; xcb_visualtype_next(&v))
            if (v.data->visual_id == scr->root_visual)
                ok = v.data->_class == XCB_VISUAL_CLASS_TRUE_COLOR && v.data->red_mask == 0xFF0000 &&
                     v.data->green_mask == 0xFF00 && v.data->blue_mask == 0xFF;
    for (xcb_format_iterator_t f = xcb_setup_pixmap_formats_iterator(xcb_get_setup(x)); f.rem; xcb_format_next(&f))
        if (f.data->depth == 24 && f.data->bits_per_pixel != 32)
            ok = 0;
    if (!ok) {
        fprintf(stderr, "not-x11: the screen is not 24-bit TrueColor 0x00RRGGBB in 32 bits (not yet)\n");
        return 1;
    }
    xcb_shm_query_version_reply_t *sv = xcb_shm_query_version_reply(x, xcb_shm_query_version(x), 0);
    shm = sv && (sv->major_version > 1 || (sv->major_version == 1 && sv->minor_version >= 2)) && !getenv("NOT_X11_NOSHM");
    free(sv);
    a_net_wm_name = atom("_NET_WM_NAME");
    a_utf8 = atom("UTF8_STRING");
    a_wm_delete = atom("WM_DELETE_WINDOW");
    a_wm_protocols = atom("WM_PROTOCOLS");
    a_active = atom("_NET_ACTIVE_WINDOW");
    a_state = atom("_NET_WM_STATE");
    a_max_v = atom("_NET_WM_STATE_MAXIMIZED_VERT");
    a_max_h = atom("_NET_WM_STATE_MAXIMIZED_HORZ");
    a_hidden = atom("_NET_WM_STATE_HIDDEN");
    a_above = atom("_NET_WM_STATE_ABOVE");
    a_change_state = atom("WM_CHANGE_STATE");
    a_wm_state = atom("WM_STATE");
    a_workarea = atom("_NET_WORKAREA");
    a_cur_desk = atom("_NET_CURRENT_DESKTOP");
    keymap_load();
    xkb_init();
    a_net_pid = atom("_NET_WM_PID");
    root_watch(0);                      /* (the root's: _NET_WORKAREA) */
    clip_init();
    struct bkmsg hello = { BKM_HELLO, 0, 0, 0, { BK_CAN_POSITION, 0, 0, 0 }, 0, 0 };
    say(&hello);
    workarea();
    layout_tell();
    xft_dpi();                          /* (the host's look: hostlook.h, 0117) */
    look_start(sock);
    atexit(look_stop);
    struct pollfd p[4] = { { sock, POLLIN, 0 }, { xcb_get_file_descriptor(x), POLLIN, 0 }, { -1, POLLIN, 0 }, { -1, POLLIN, 0 } };
    if (argc > 1 && argv[1][0])
        setenv("DISPLAY", argv[1], 1);  /* (the file chooser's display: ours) */
    for (;;) {
        xcb_generic_event_t *e;
        while ((e = xcb_poll_for_event(x))) {
            event(e);
            free(e);
        }
        xcb_flush(x);
        if (xcb_connection_has_error(x)) {
            fprintf(stderr, "not-x11: the X connection broke\n");
            return 1;
        }
        p[2].fd = ch.fd;
        p[3].fd = look_fd;
        if (poll(p, 4, settling() ? 50 : -1) < 0 && errno != EINTR)
            return 1;
        settle(now_ms());
        if (look_fd >= 0 && (p[3].revents & (POLLIN | POLLHUP | POLLERR)))
            look_read(sock);
        if (ch.fd >= 0 && (p[2].revents & (POLLIN | POLLHUP | POLLERR)))
            chooser_read();
        if ((p[0].revents & (POLLIN | POLLHUP)) && !receive())
            return 0;
    }
}

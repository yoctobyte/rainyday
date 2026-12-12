/* NOT's win32k (ticket 0084, M4): the top-level windows as the display
   backend sees them (w32k_backend.h). Each shown top-level window gets a
   backend window; its surface's damage is gathered and presented at
   display_flush (after each win32k call that drew).

   Every backend is a helper process (owner 12-07: isolation, licences):
   NOT_DISPLAY=x11 runs not-x11 (backend_proto.h), NOT_DISPLAY=x11::1 hands
   it ":1"; NOT_DISPLAY=ppm:DIR runs not-ppm, each window as DIR/<title>.ppm
   (for tests). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "backend_proto.h"

#include "w32k.h"
#include "not.h"
#include "w32k_backend.h"

/* ---- remote: a helper process (backend_proto.h) ---- */

struct bk_window { uint64_t hwnd; };

static int rfd = -1;                    /* the socket to it; -1: gone */
static pid_t rpid;
static char rname[64];

static void remote_lost(const char *why)
{
    fprintf(stderr, "not: display %s: %s; windows no longer shown\n", rname, why);
    close(rfd);
    rfd = -1;
    if (rpid > 0)
        waitpid(rpid, 0, WNOHANG);
}

static void remote_send(uint32_t type, uint64_t id, uint64_t owner, const int32_t a[4], int32_t kind,
                        const void *data, uint32_t len, int fd)
{
    if (rfd < 0)
        return;
    struct bkmsg m = { type, len, id, owner, { 0, 0, 0, 0 }, kind, 0 };
    if (a)
        memcpy(m.a, a, sizeof m.a);
    struct iovec v[2] = { { &m, sizeof m }, { (void *)data, len } };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    struct msghdr h = { 0, 0, v, len ? 2 : 1, 0, 0, 0 };
    if (fd >= 0) {
        memset(&cm, 0, sizeof cm);
        h.msg_control = cm.b;
        h.msg_controllen = sizeof cm.b;
        struct cmsghdr *c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    size_t want = sizeof m + len;
    ssize_t n = sendmsg(rfd, &h, MSG_NOSIGNAL);
    while (n >= 0 && (size_t)n < want) {        /* (a stream: the rest, without the fd again) */
        size_t done = (size_t)n;
        const char *rest = done < sizeof m ? (const char *)&m + done : (const char *)data + (done - sizeof m);
        size_t left = done < sizeof m ? sizeof m - done : want - done;
        ssize_t k = send(rfd, rest, left, MSG_NOSIGNAL);
        if (k < 0)
            n = k;
        else
            n += k;
    }
    if (n < 0)
        remote_lost(strerror(errno));
}

static int remote_start(const char *name, const char *arg)
{
    int sv[2];
    char path[512];
    const char *dir = getenv("NOT_LIBEXEC") ? getenv("NOT_LIBEXEC") : "/usr/lib/not";
    snprintf(path, sizeof path, "%s/not-%s", dir, name);
    snprintf(rname, sizeof rname, "%s", name);
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
        return -1;
    rpid = fork();
    if (rpid == 0) {
        dup2(sv[1], 3);                 /* (dup2 clears close-on-exec) */
        execl(path, path, arg ? arg : "", (char *)0);
        fprintf(stderr, "not: display: %s: %s\n", path, strerror(errno));
        _exit(127);
    }
    close(sv[1]);
    if (rpid < 0) {
        close(sv[0]);
        return -1;
    }
    rfd = sv[0];
    /* its HELLO (15 s at most: a loaded machine, a slow X server) */
    struct bkmsg m;
    struct pollfd p = { rfd, POLLIN, 0 };
    if (poll(&p, 1, 15000) != 1 || recv(rfd, &m, sizeof m, MSG_WAITALL) != (ssize_t)sizeof m || m.type != BKM_HELLO) {
        remote_lost("no hello");
        return -1;
    }
    return m.a[0];                      /* (its capabilities) */
}

static struct bk_window *remote_create(uint64_t hwnd, int kind, struct bk_window *owner, int32_t x, int32_t y, int32_t w, int32_t h)
{
    struct bk_window *b = calloc(1, sizeof *b);
    if (!b)
        return 0;
    b->hwnd = hwnd;
    int32_t a[4] = { x, y, w, h };
    remote_send(BKM_CREATE, hwnd, owner ? owner->hwnd : 0, a, kind, 0, 0, -1);
    return b;
}

static void remote_destroy(struct bk_window *b)
{
    remote_send(BKM_DESTROY, b->hwnd, 0, 0, 0, 0, 0, -1);
    free(b);
}

static void remote_configure(struct bk_window *b, int32_t x, int32_t y, int32_t w, int32_t h)
{
    int32_t a[4] = { x, y, w, h };
    remote_send(BKM_CONFIGURE, b->hwnd, 0, a, 0, 0, 0, -1);
}

static void remote_show(struct bk_window *b, int shown)
{
    remote_send(BKM_SHOW, b->hwnd, 0, 0, shown, 0, 0, -1);
}

static void remote_title(struct bk_window *b, const char *t)
{
    size_t n = strlen(t);
    if (n > BKM_MAX - sizeof(struct bkmsg))
        n = BKM_MAX - sizeof(struct bkmsg);
    remote_send(BKM_TITLE, b->hwnd, 0, 0, 0, t, (uint32_t)n, -1);
}

static void remote_buffer(struct bk_window *b, const uint32_t *px, int fd, int32_t w, int32_t h)
{
    (void)px;
    int32_t a[4] = { 0, 0, w, h };
    remote_send(BKM_BUFFER, b->hwnd, 0, a, 0, 0, 0, fd);
}

static void remote_present(struct bk_window *b, const int32_t d[4])
{
    remote_send(BKM_PRESENT, b->hwnd, 0, d, 0, 0, 0, -1);
}

static void remote_state(struct bk_window *b, int state)
{
    remote_send(BKM_STATE, b->hwnd, 0, 0, state, 0, 0, -1);
}

static void remote_above(struct bk_window *b, int on)
{
    remote_send(BKM_ABOVE, b->hwnd, 0, 0, on, 0, 0, -1);
}

static void remote_shape(struct bk_window *b, const int32_t (*r)[4], int n)
{
    enum { CAP = (BKM_MAX - sizeof(struct bkmsg)) / 16 };
    int32_t (*v)[4] = n > CAP ? malloc((size_t)n * 16) : 0;
    if (v) {                            /* (too many: neighbours merged into their bounding boxes until they fit) */
        memcpy(v, r, (size_t)n * 16);
        while (n > CAP) {
            int m = 0;
            for (int i = 0; i < n; i += 2) {
                int32_t *a = v[i], *c = i + 1 < n ? v[i + 1] : v[i];
                int32_t u[4] = { a[0] < c[0] ? a[0] : c[0], a[1] < c[1] ? a[1] : c[1],
                                 a[2] > c[2] ? a[2] : c[2], a[3] > c[3] ? a[3] : c[3] };
                memcpy(v[m++], u, 16);
            }
            n = m;
        }
        r = (const int32_t (*)[4])v;
    } else if (n > CAP)
        n = -1;                         /* (no memory: unshaped) */
    static const int32_t none[4];      /* (an empty region: one empty rectangle, nothing shown) */
    if (n == 0)
        r = (const int32_t (*)[4])none, n = 1;
    remote_send(BKM_SHAPE, b->hwnd, 0, 0, 0, n > 0 ? (const void *)r : 0, n > 0 ? (uint32_t)n * 16 : 0, -1);
    free(v);
}

static void remote_warp(int32_t x, int32_t y)
{
    int32_t a[4] = { x, y, 0, 0 };
    remote_send(BKM_WARP, 0, 0, a, 0, 0, 0, -1);
}

static void remote_activate(struct bk_window *b)
{
    remote_send(BKM_FOCUS, b->hwnd, 0, 0, 1, 0, 0, -1);
}

static void remote_cursor(struct bk_window *b, const char *name)
{
    remote_send(BKM_CURSOR, b->hwnd, 0, 0, 0, name, (uint32_t)strlen(name), -1);
}

static void remote_movesize(struct bk_window *b, int edges)
{
    remote_send(BKM_MOVESIZE, b->hwnd, 0, 0, edges, 0, 0, -1);
}

static struct backend remote = {
    "remote", 0, 0, remote_create, remote_destroy, remote_configure, remote_show, remote_title, remote_buffer,
    remote_present, remote_state, remote_above, remote_warp, remote_activate, remote_cursor, remote_shape,
    remote_movesize,
};


/* ---- the top-level windows ---- */

static struct backend *bk;

#define NTOP 256
static struct top {
    uint32_t w;                         /* the window (offset) */
    struct bk_window *b;
    int shown;
    int32_t damage[4];                  /* l t r b; empty: l >= r */
    uint32_t gen;                       /* the surface's buffer the backend has */
} tops[NTOP];

void display_init(void)
{
    const char *e = getenv("NOT_DISPLAY");
    if (!e || !*e)
        return;                         /* (none: windows draw, nothing shows) */
    const char *colon = strchr(e, ':');
    size_t n = colon ? (size_t)(colon - e) : strlen(e);
    char name[64];
    snprintf(name, sizeof name, "%.*s", (int)(n < 63 ? n : 63), e);
    int caps = remote_start(name, colon ? colon + 1 : 0);
    if (caps < 0) {
        fprintf(stderr, "not: display %s: its helper did not start\n", e);
        return;
    }
    remote.caps = (unsigned)caps;
    bk = &remote;
}

static struct top *top_find(uint32_t w, int make)
{
    struct top *f = 0;
    for (int i = 0; i < NTOP; i++) {
        if (tops[i].w == w)
            return &tops[i];
        if (!tops[i].w && !f)
            f = &tops[i];
    }
    if (!make || !f)
        return 0;
    memset(f, 0, sizeof *f);
    f->w = w;
    return f;
}

static void rect_of(uint32_t w, int32_t r[4])
{
    memcpy(r, AREA(w + W32K_WND_rcWindow), 16);
}

static void title_of(uint32_t w, char *out, size_t n)
{
    uint32_t len = A32(w + W32K_WND_strName + W32K_LARGE_UNICODE_STRING_Length) / 2;
    uint64_t buf = A64(w + W32K_WND_strName + W32K_LARGE_UNICODE_STRING_Buffer);
    size_t o = 0;
    for (uint32_t i = 0; buf && i < len && o + 5 < n; i++)
        o += utf8(((uint16_t *)AREA(OFF(buf)))[i], out + o);
    out[o] = 0;
}

void display_shown(uint32_t w, int shown)
{
    struct top *t = top_find(w, shown);
    if (!t || !bk)
        return;
    if (shown && !t->b) {
        int32_t r[4];
        char title[256];
        rect_of(w, r);
        uint32_t style = A32(w + W32K_WND_style);
        uint64_t owner = A64(w + W32K_WND_spwndOwner);
        struct top *o = owner ? top_find(OFF(owner), 0) : 0;
        t->b = bk->create(A64(w + W32K_WND_head + W32K_THRDESKHEAD_h), (style & 0x80000000u) ? BK_POPUP : BK_TOPLEVEL,
                          o ? o->b : 0, r[0], r[1], r[2] - r[0], r[3] - r[1]);
        if (!t->b)
            return;
        title_of(w, title, sizeof title);
        bk->title(t->b, title);
        if ((A32(w + W32K_WND_ExStyle) & 0x8u /* WS_EX_TOPMOST */) && bk->above)
            bk->above(t->b, 1);
        const int32_t (*sr)[4];
        int sn = win_shape(w, &sr);
        if (sn >= 0 && bk->shape)
            bk->shape(t->b, sr, sn);
    }
    if (t->b && t->shown != shown)
        bk->show(t->b, shown);
    t->shown = shown;
    if (shown) {                        /* (all of it, once shown) */
        int32_t r[4];
        rect_of(w, r);
        int32_t all[4] = { 0, 0, r[2] - r[0], r[3] - r[1] };
        display_damage(w, all);
    }
}

void display_moved(uint32_t w)
{
    struct top *t = top_find(w, 0);
    if (!t || !t->b)
        return;
    int32_t r[4];
    rect_of(w, r);
    bk->configure(t->b, r[0], r[1], r[2] - r[0], r[3] - r[1]);
}

void display_shape(uint32_t w)
{
    struct top *t = top_find(w, 0);
    const int32_t (*r)[4];
    if (t && t->b && bk->shape) {
        int n = win_shape(w, &r);
        bk->shape(t->b, r, n);
    }
}

void display_titled(uint32_t w)
{
    struct top *t = top_find(w, 0);
    char title[256];
    if (!t || !t->b)
        return;
    title_of(w, title, sizeof title);
    bk->title(t->b, title);
}

void display_state(uint32_t w, int state)
{
    struct top *t = top_find(w, 0);
    if (t && t->b && bk->state)
        bk->state(t->b, state);
}

void display_above(uint32_t w, int on)
{
    struct top *t = top_find(w, 0);
    if (t && t->b && bk->above)
        bk->above(t->b, on);
}

int display_movesize(uint32_t w, int hit)
{
    struct top *t = top_find(w, 0);
    if (!t || !t->b || (bk->caps & BK_CAN_POSITION) || !bk->movesize)
        return 0;
    /* HTCAPTION 2; HTLEFT 10, HTRIGHT, HTTOP, HTTOPLEFT, HTTOPRIGHT, HTBOTTOM, HTBOTTOMLEFT, HTBOTTOMRIGHT 17 */
    static const int8_t edges[8] = { 4, 8, 1, 5, 9, 2, 6, 10 };
    if (hit != 2 && (hit < 10 || hit > 17))
        return 0;
    bk->movesize(t->b, hit == 2 ? 0 : edges[hit - 10]);
    return 1;
}

void display_activate(uint32_t w)
{
    struct top *t = top_find(w, 0);
    if (t && t->b && bk->activate)
        bk->activate(t->b);
}

/* the cursor: told the window the pointer is over, when either changes */
static uint32_t ptr_top, shown_top;
static char cur_name[32], shown_name[32];

static void cursor_tell(void)
{
    struct top *t = ptr_top ? top_find(ptr_top, 0) : 0;
    if (!t || !t->b || !bk->cursor || !cur_name[0] || (shown_top == ptr_top && !strcmp(shown_name, cur_name)))
        return;
    bk->cursor(t->b, cur_name);
    shown_top = ptr_top;
    snprintf(shown_name, sizeof shown_name, "%s", cur_name);
}

void display_cursor(const char *name)
{
    snprintf(cur_name, sizeof cur_name, "%s", name);
    cursor_tell();
}

void display_pointer_in(uint32_t top)
{
    ptr_top = top;
    cursor_tell();
}

void display_warp(int32_t x, int32_t y)
{
    if (bk && bk->warp)
        bk->warp(x, y);
}

void display_gone(uint32_t w)
{
    struct top *t = top_find(w, 0);
    if (!t)
        return;
    if (t->b)
        bk->destroy(t->b);
    memset(t, 0, sizeof *t);
}

void display_damage(uint32_t w, const int32_t r[4])
{
    struct top *t = w ? top_find(w, 0) : 0;   /* (0: a bitmap's pixels) */
    if (!t || !t->shown || r[0] >= r[2] || r[1] >= r[3])
        return;
    int32_t *d = t->damage;
    if (d[0] >= d[2]) {
        memcpy(d, r, 16);
        return;
    }
    if (r[0] < d[0]) d[0] = r[0];
    if (r[1] < d[1]) d[1] = r[1];
    if (r[2] > d[2]) d[2] = r[2];
    if (r[3] > d[3]) d[3] = r[3];
}

const uint32_t *gdi_surface(uint32_t top, int *width, int *height, int *fd, uint32_t *gen);

void display_flush(void)
{
    if (!bk)
        return;
    for (int i = 0; i < NTOP; i++) {
        struct top *t = &tops[i];
        if (!t->w || !t->b || !t->shown || t->damage[0] >= t->damage[2])
            continue;
        int width, height, fd;
        uint32_t gen;
        const uint32_t *px = gdi_surface(t->w, &width, &height, &fd, &gen);
        if (px) {
            if (gen != t->gen) {
                bk->buffer(t->b, px, fd, width, height);
                t->gen = gen;
            }
            bk->present(t->b, t->damage);
        }
        memset(t->damage, 0, sizeof t->damage);
    }
}

static int clip_memfd(const void *p, size_t n)
{
    int fd = memfd_create("not-clip", MFD_CLOEXEC);
    for (size_t at = 0; fd >= 0 && at < n;) {
        ssize_t k = write(fd, (const char *)p + at, n - at);
        if (k <= 0) {
            close(fd);
            return -1;
        }
        at += (size_t)k;
    }
    return fd;
}

/* the clipboard's image (PNG) to the host's clipboard; add: offered with the text just sent */
void display_clip_image(const uint8_t *png, size_t n, int add)
{
    if (!bk || rfd < 0)
        return;
    int32_t a[4] = { (int32_t)n, add, 0, 0 };
    int fd = clip_memfd(png, n);
    if (fd < 0)
        return;
    remote_send(BKM_CLIP, 0, 0, a, 2, 0, 0, fd);
    close(fd);
}

void display_clip_offer(const char *utf8, size_t n)
{
    if (!bk || rfd < 0)
        return;
    int32_t a[4] = { (int32_t)n, 0, 0, 0 };
    if (!utf8) {
        remote_send(BKM_CLIP, 0, 0, a, 0, 0, 0, -1);
        return;
    }
    int fd = clip_memfd(utf8, n);
    if (fd < 0)
        return;
    remote_send(BKM_CLIP, 0, 0, a, 1, 0, 0, fd);
    close(fd);
}

int display_file_dialog(uint64_t cookie, uint64_t owner, int save, uint32_t flags, uint32_t index,
                        const char *body, uint32_t len)
{
    if (!bk || rfd < 0 || len > BKM_MAX - sizeof(struct bkmsg))
        return -1;
    int32_t a[4] = { (int32_t)flags, (int32_t)index, 0, 0 };
    remote_send(BKM_FILEDIALOG, cookie, owner, a, save, body, len, -1);
    return 0;
}

/* ---- input: what the helper says (backend_proto.h) ---- */

int display_fd(void)
{
    return rfd;
}

/* one message from the helper, read and acted on */
void display_input(void)
{
    struct bkmsg m;
    char skip[256];
    static char body[BKM_MAX];
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    struct iovec v = { &m, sizeof m };
    struct msghdr mh = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
    ssize_t n = recvmsg(rfd, &mh, MSG_CMSG_CLOEXEC);
    int fd = -1;
    for (struct cmsghdr *c = n > 0 ? CMSG_FIRSTHDR(&mh) : 0; c; c = CMSG_NXTHDR(&mh, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(c), sizeof fd);
    if (n > 0 && (size_t)n < sizeof m && recv(rfd, (char *)&m + n, sizeof m - (size_t)n, MSG_WAITALL) == (ssize_t)(sizeof m - (size_t)n))
        n = sizeof m;
    if (n != (ssize_t)sizeof m) {
        if (fd >= 0)
            close(fd);
        remote_lost(n == 0 ? "it ended" : "a short message");
        return;
    }
    if (m.type == BKM_CLIP && !m.len) {     /* (the host's clipboard's text or image: in the fd) */
        uint32_t len = (uint32_t)m.a[0];
        char *t = fd >= 0 && (m.kind == 1 || m.kind == 2) && len <= (64u << 20) ? malloc(len + 1) : 0;
        if (t && pread(fd, t, len, 0) == (ssize_t)len) {
            if (m.kind == 1)
                win_clip_host(t, len);
            else
                win_clip_host_image((const uint8_t *)t, len, m.a[1] != 0);
        }
        free(t);
        if (fd >= 0)
            close(fd);
        display_flush();
        return;
    }
    if (fd >= 0)
        close(fd);
    if (m.type == BKM_KEYMAP && m.len < sizeof body) {         /* (the host's active layout's keys) */
        if (m.len && recv(rfd, body, m.len, MSG_WAITALL) != (ssize_t)m.len) {
            remote_lost("a short message");
            return;
        }
        win_keymap((const uint8_t *)body, m.len);
        return;
    }
    if (m.type == BKM_LAYOUT && m.len < sizeof body) {         /* (the host's keyboard layouts) */
        if (m.len && recv(rfd, body, m.len, MSG_WAITALL) != (ssize_t)m.len) {
            remote_lost("a short message");
            return;
        }
        win_layout(m.kind, (const char *)body, m.len);
        display_flush();
        return;
    }
    if (m.type == BKM_SETTINGS && m.len < sizeof body) {       /* (the host desktop's look: 0117) */
        if (m.len && recv(rfd, body, m.len, MSG_WAITALL) != (ssize_t)m.len) {
            remote_lost("a short message");
            return;
        }
        host_settings((const char *)body, m.len);
        display_flush();
        return;
    }
    if (m.type == BKM_FILEDIALOG && m.len <= sizeof body) {    /* (the chooser's answer: its paths) */
        if (m.len && recv(rfd, body, m.len, MSG_WAITALL) != (ssize_t)m.len) {
            remote_lost("a short message");
            return;
        }
        host_answer(m.id, m.kind, m.a[0], body, m.len);
        return;
    }
    for (uint32_t left = m.len; left;) {        /* (a body: none of the others has one) */
        uint32_t k = left < sizeof skip ? left : (uint32_t)sizeof skip;
        if (recv(rfd, skip, k, MSG_WAITALL) != (ssize_t)k) {
            remote_lost("a short message");
            return;
        }
        left -= k;
    }
    switch (m.type) {
    case BKM_POINTER:
        win_pointer(m.id, m.kind, (int)m.owner, m.a, (uint32_t)m.pad);
        break;
    case BKM_KEY:
        win_key(m.id, m.kind != 0, (uint32_t)m.a[0], (uint32_t)m.a[1], (uint32_t)m.a[2]);
        break;
    case BKM_CLOSE:
        win_close(m.id);
        break;
    case BKM_STATE:
        win_state(m.id, m.kind);
        break;
    case BKM_CONFIGURE:             /* (the host's window manager: x y w h on the screen) */
        win_host_pos(m.id, m.a);
        break;
    case BKM_FOCUS:
        win_focus(m.id, m.kind);
        break;
    case BKM_WORKAREA:
        win_workarea(m.a);
        break;
    }
    display_flush();
}

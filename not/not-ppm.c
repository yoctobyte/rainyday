/* not-ppm: a display backend helper (backend_proto.h) that writes each
   presented window's pixels to DIR/<its title>.ppm (P6): for tests (it runs
   NOT's out-of-process path: the socket, shared memory, fd passing) and
   for looking. NOT_DISPLAY=ppm:DIR.
   Input, for tests: lines appended to DIR/input (read as they come), each
   for the window with that title (the rest of the line), coordinates in
   the window (its top left 0 0):
     move X Y TITLE | down B X Y TITLE | up B X Y TITLE | click B X Y TITLE
     key VK CH TITLE (down and up; CH the character typed, decimal, 0 none)
     close TITLE                         (B: 1 left, 2 right, 3 middle)
     state N TITLE (the host's window manager: 0 restored, 1 minimized, 2 maximized)
     place X Y W H TITLE (the host's window manager moved and sized it, on the screen)
     wheel D X Y TITLE (D: the turn, 120 a notch up)
     focus N TITLE (the host's focus came to it: 1, went elsewhere: 0)
     layout G NAMES[;VARIANTS] (the host's keyboard layouts, XKB's names "us,de", G the active: BKM_LAYOUT)
     keymap SC:VK:C0,C1,C2,C3 ... (the active layout's keys, hex: scan code, VK, characters by level: BKM_KEYMAP)
     settings KEY=VALUE ... (the host desktop's look: scheme=dark accent=RRGGBB dpi=N: BKM_SETTINGS)
   NOT_PPM_WORKAREA="L T R B": the work area told (as a window manager's panels leave it)
     cc -O2 -static -o not-ppm not-ppm.c */
#define _GNU_SOURCE
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "backend_proto.h"

#define NWIN 256
static struct win { uint64_t id; char title[128]; uint32_t *px; int32_t w, h, x, y; unsigned seq; } wins[NWIN];
static unsigned seqs;
static const char *dir = ".";

static struct win *win_of(uint64_t id, int make)
{
    struct win *f = 0;
    for (int i = 0; i < NWIN; i++) {
        if (wins[i].id == id)
            return &wins[i];
        if (!wins[i].id && !f)
            f = &wins[i];
    }
    if (make && f) {
        memset(f, 0, sizeof *f);
        f->id = id;
        f->seq = ++seqs;
        snprintf(f->title, sizeof f->title, "%llx", (unsigned long long)id);
    }
    return make ? f : 0;
}

static void unbuffer(struct win *w)
{
    if (w->px)
        munmap(w->px, (size_t)w->w * (size_t)w->h * 4);
    w->px = 0;
}

static void write_ppm(struct win *w)
{
    char p[512], tmp[520];
    snprintf(p, sizeof p, "%s/%s.ppm", dir, w->title);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    size_t n = (size_t)w->w * (size_t)w->h;
    uint8_t *rgb = malloc(n * 3 + 1);           /* (all at once: one write, whatever the C library buffers) */
    if (!rgb) {
        fclose(f);
        unlink(tmp);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        rgb[3 * i] = (uint8_t)(w->px[i] >> 16);
        rgb[3 * i + 1] = (uint8_t)(w->px[i] >> 8);
        rgb[3 * i + 2] = (uint8_t)w->px[i];
    }
    fprintf(f, "P6\n%d %d\n255\n", (int)w->w, (int)w->h);
    int bad = fwrite(rgb, 3, n, f) != n;
    free(rgb);
    if (fclose(f) == 0 && !bad)
        rename(tmp, p);
    else
        unlink(tmp);
}

/* (several with that title, as menus' popups: the newest) */
/* the window titled t (the newest), else the newest whose title has t in it (a program's "*" for changes) */
static struct win *win_titled(const char *t)
{
    struct win *f = 0;
    for (int i = 0; i < NWIN; i++)
        if (wins[i].id && !strcmp(wins[i].title, t) && (!f || wins[i].seq > f->seq))
            f = &wins[i];
    for (int i = 0; !f && *t && i < NWIN; i++)
        if (wins[i].id && strstr(wins[i].title, t) && (!f || wins[i].seq > f->seq))
            f = &wins[i];
    return f;
}

static void say(uint32_t type, uint64_t id, uint64_t owner, int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t kind)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int32_t ms = (int32_t)((uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000) | 1);
    struct bkmsg m = { type, 0, id, owner, { a0, a1, a2, a3 }, kind, type == BKM_POINTER ? ms : 0 };
    if (send(3, &m, sizeof m, MSG_NOSIGNAL) != (ssize_t)sizeof m)
        exit(0);
}

/* the file chooser asked for (BKM_FILEDIALOG): its cookie, until the test's "choose" line answers it */
static uint64_t chooser;
static int chooser_kind;                /* (3 a colour: "choose #rrggbb"; 4 a message box: "choose ID", the button) */

static void choose(int kind, const char *paths)
{
    char body[BKM_MAX - sizeof(struct bkmsg)];
    uint32_t n = 0;
    int32_t a0 = 0;
    if (kind == 0 && chooser_kind == 3)
        n = (uint32_t)snprintf(body, 16, "%.7s", paths) + 1;
    if (kind == 0 && chooser_kind == 4)
        a0 = atoi(paths);
    for (const char *p = paths; kind == 0 && chooser_kind < 3 && *p;) {     /* (the paths: space-separated) */
        size_t k = strcspn(p, " ");
        if (k && n + k + 1 < sizeof body) {
            memcpy(body + n, p, k);
            n += (uint32_t)k;
            body[n++] = 0;
        }
        p += k;
        p += strspn(p, " ");
    }
    struct bkmsg m = { BKM_FILEDIALOG, n, chooser, 0, { a0, 0, 0, 0 }, kind, 0 };
    chooser = 0;
    struct iovec v[2] = { { &m, sizeof m }, { body, n } };
    struct msghdr h = { 0, 0, v, n ? 2 : 1, 0, 0, 0 };
    if (sendmsg(3, &h, MSG_NOSIGNAL) != (ssize_t)(sizeof m + n))
        exit(0);
}

/* one line of DIR/input */
static void input_line(char *l)
{
    char cmd[16];
    int b = 0, x = 0, y = 0, n = 0, h = 0, k0 = 0;
    if (sscanf(l, "%15s %n", cmd, &n) != 1)
        return;
    char *rest = l + n;
    if (!strcmp(cmd, "choose") || !strcmp(cmd, "choose-cancel") || !strcmp(cmd, "choose-none")) {
        fprintf(stderr, "not-ppm: input: %s%s\n", l, chooser ? "" : " (no chooser open)");
        if (chooser)
            choose(cmd[6] ? (cmd[7] == 'c' ? 1 : 2) : 0, rest);
        return;
    }
    if (!strcmp(cmd, "layout") && sscanf(rest, "%d %n", &x, &k0) == 1) {  /* (no window: the host's) */
        char body[256];
        int m = snprintf(body, sizeof body, "%s", rest + k0);
        char *semi = strchr(body, ';');
        if (semi)
            *semi = '\n';
        else if (m + 1 < (int)sizeof body)
            body[m++] = '\n', body[m] = 0;
        fprintf(stderr, "not-ppm: input: %s\n", l);
        struct bkmsg lm = { BKM_LAYOUT, (uint32_t)strlen(body), 0, 0, { 0, 0, 0, 0 }, x, 0 };
        struct iovec v[2] = { { &lm, sizeof lm }, { body, lm.len } };
        struct msghdr hm = { 0, 0, v, 2, 0, 0, 0 };
        if (sendmsg(3, &hm, MSG_NOSIGNAL) != (ssize_t)(sizeof lm + lm.len))
            exit(0);
        return;
    }
    if (!strcmp(cmd, "settings")) {     /* (the host desktop's look: one "key=value" a line) */
        char body[512];
        int m = 0;
        char *save = 0;
        for (char *t = strtok_r(rest, " ", &save); t && m < (int)sizeof body - 2; t = strtok_r(0, " ", &save))
            m += snprintf(body + m, sizeof body - (size_t)m, "%s\n", t);
        if (m > (int)sizeof body - 1)
            m = (int)sizeof body - 1;
        fprintf(stderr, "not-ppm: input: settings\n");
        struct bkmsg sm = { BKM_SETTINGS, (uint32_t)m, 0, 0, { 0, 0, 0, 0 }, 0, 0 };
        struct iovec v[2] = { { &sm, sizeof sm }, { body, (size_t)m } };
        struct msghdr hm = { 0, 0, v, 2, 0, 0, 0 };
        if (sendmsg(3, &hm, MSG_NOSIGNAL) != (ssize_t)(sizeof sm + (size_t)m))
            exit(0);
        return;
    }
    if (!strcmp(cmd, "keymap")) {
        uint8_t body[128 * 20];
        uint32_t n = 0;
        char *save = 0;
        for (char *t = strtok_r(rest, " ", &save); t && n + 20 <= sizeof body; t = strtok_r(0, " ", &save)) {
            unsigned sc, vk, ch[4] = { 0, 0, 0, 0 };
            if (sscanf(t, "%x:%x:%x,%x,%x,%x", &sc, &vk, &ch[0], &ch[1], &ch[2], &ch[3]) < 3)
                continue;
            memset(body + n, 0, 20);
            body[n] = (uint8_t)sc, body[n + 1] = (uint8_t)vk;
            memcpy(body + n + 4, ch, 16);
            n += 20;
        }
        fprintf(stderr, "not-ppm: input: keymap, %u keys\n", n / 20);
        struct bkmsg km = { BKM_KEYMAP, n, 0, 0, { 0, 0, 0, 0 }, 0, 0 };
        struct iovec v[2] = { { &km, sizeof km }, { body, n } };
        struct msghdr hm = { 0, 0, v, 2, 0, 0, 0 };
        if (sendmsg(3, &hm, MSG_NOSIGNAL) != (ssize_t)(sizeof km + n))
            exit(0);
        return;
    }
    int k = 0;
    if (!strcmp(cmd, "move") && sscanf(rest, "%d %d %n", &x, &y, &k) == 2) {
    } else if ((!strcmp(cmd, "down") || !strcmp(cmd, "up") || !strcmp(cmd, "click")) &&
               sscanf(rest, "%d %d %d %n", &b, &x, &y, &k) == 3) {
    } else if ((!strcmp(cmd, "key") || !strcmp(cmd, "keydown") || !strcmp(cmd, "keyup")) &&
               sscanf(rest, "%d %d %n", &x, &y, &k) == 2) {
    } else if (!strcmp(cmd, "close")) {
    } else if (!strcmp(cmd, "state") && sscanf(rest, "%d %n", &x, &k) == 1) {
    } else if (!strcmp(cmd, "focus") && sscanf(rest, "%d %n", &x, &k) == 1) {
    } else if (!strcmp(cmd, "wheel") && sscanf(rest, "%d %d %d %n", &b, &x, &y, &k) == 3) {
    } else if (!strcmp(cmd, "place") && sscanf(rest, "%d %d %d %d %n", &x, &y, &b, &h, &k) == 4) {
    } else {
        fprintf(stderr, "not-ppm: input: %s?\n", l);
        return;
    }
    struct win *w = win_titled(rest + k);
    fprintf(stderr, "not-ppm: input: %s\n", l);
    if (!w) {
        fprintf(stderr, "not-ppm: input: no window \"%s\"\n", rest + k);
        return;
    }
    if (!strcmp(cmd, "move"))
        say(BKM_POINTER, w->id, 0, x, y, w->x + x, w->y + y, BK_PTR_MOVE);
    else if (!strcmp(cmd, "key")) {    /* (x: the virtual key, y: the character; its scan code made up) */
        say(BKM_KEY, w->id, 0, x, 0x80 + (x & 0x7F), y, 0, 1);
        say(BKM_KEY, w->id, 0, x, 0x80 + (x & 0x7F), 0, 0, 0);
    } else if (!strcmp(cmd, "keydown") || !strcmp(cmd, "keyup"))      /* (one of them: a key held, Alt say) */
        say(BKM_KEY, w->id, 0, x, 0x80 + (x & 0x7F), y, 0, cmd[3] == 'd');
    else if (!strcmp(cmd, "close"))
        say(BKM_CLOSE, w->id, 0, 0, 0, 0, 0, 0);
    else if (!strcmp(cmd, "state"))     /* (as the host's window manager would: 0 restored, 1 minimized, 2 maximized) */
        say(BKM_STATE, w->id, 0, 0, 0, 0, 0, x);
    else if (!strcmp(cmd, "focus"))
        say(BKM_FOCUS, w->id, 0, 0, 0, 0, 0, x);
    else if (!strcmp(cmd, "wheel"))
        say(BKM_POINTER, w->id, (uint64_t)(int64_t)b, x, y, w->x + x, w->y + y, BK_PTR_WHEEL);
    else if (!strcmp(cmd, "place"))
        say(BKM_CONFIGURE, w->id, 0, x, y, b, h, 0);
    else {
        say(BKM_POINTER, w->id, 0, x, y, w->x + x, w->y + y, BK_PTR_MOVE);
        if (strcmp(cmd, "up"))
            say(BKM_POINTER, w->id, (uint64_t)b, x, y, w->x + x, w->y + y, BK_PTR_DOWN);
        if (strcmp(cmd, "down"))
            say(BKM_POINTER, w->id, (uint64_t)b, x, y, w->x + x, w->y + y, BK_PTR_UP);
    }
}

/* the lines added to DIR/input since last time */
static void input_poll(void)
{
    static off_t at;
    static char line[600];
    static size_t ll;
    char p[512];
    snprintf(p, sizeof p, "%s/input", dir);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    char b[1024];
    ssize_t n;
    while ((n = pread(fd, b, sizeof b, at)) > 0) {
        at += n;
        for (ssize_t i = 0; i < n; i++) {
            if (b[i] == '\n') {
                line[ll] = 0;
                input_line(line);
                ll = 0;
            } else if (ll + 1 < sizeof line)
                line[ll++] = b[i];
        }
    }
    close(fd);
}

int main(int argc, char **argv)
{
    static char buf[BKM_MAX];
    if (argc > 1 && argv[1][0])
        dir = argv[1];
    struct bkmsg hello = { BKM_HELLO, 0, 0, 0, { 1 /* BK_CAN_POSITION */, 0, 0, 0 }, 0, 0 };
    if (send(3, &hello, sizeof hello, MSG_NOSIGNAL) != (ssize_t)sizeof hello)
        return 1;
    const char *wa = getenv("NOT_PPM_WORKAREA");   /* "l t r b": the host's panels, as a window manager tells */
    struct bkmsg area = { BKM_WORKAREA, 0, 0, 0, { 0, 0, 0, 0 }, 0, 0 };
    if (wa && sscanf(wa, "%d %d %d %d", &area.a[0], &area.a[1], &area.a[2], &area.a[3]) == 4)
        (void)!send(3, &area, sizeof area, MSG_NOSIGNAL);
    for (;;) {
        struct pollfd pf = { 3, POLLIN, 0 };
        int ready = poll(&pf, 1, 50);
        input_poll();                   /* (the test's input, if any) */
        if (ready <= 0)
            continue;
        struct bkmsg m;
        union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
        struct iovec v = { &m, sizeof m };
        struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
        ssize_t n = recvmsg(3, &h, MSG_CMSG_CLOEXEC);
        if (n <= 0)
            return 0;
        int fd = -1;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
                memcpy(&fd, CMSG_DATA(c), sizeof fd);
        if ((size_t)n < sizeof m && recv(3, (char *)&m + n, sizeof m - (size_t)n, MSG_WAITALL) != (ssize_t)(sizeof m - (size_t)n))
            return 0;
        if (m.len > sizeof buf || (m.len && recv(3, buf, m.len, MSG_WAITALL) != (ssize_t)m.len))
            return 0;
        struct win *w = win_of(m.id, m.type == BKM_CREATE);
        if (w && (m.type == BKM_CREATE || m.type == BKM_CONFIGURE)) {
            w->x = m.a[0];
            w->y = m.a[1];
        }
        switch (m.type) {
        case BKM_DESTROY:
            if (w) {
                unbuffer(w);
                w->id = 0;
            }
            break;
        case BKM_TITLE:
            if (w && m.len) {           /* (a file name: no slashes, no dot first) */
                size_t o = 0;
                for (uint32_t i = 0; i < m.len && o + 1 < sizeof w->title; i++) {
                    char ch = buf[i];
                    ch = (ch == '/' || (ch == '.' && !o) || (unsigned char)ch < 32) ? '_' : ch;
                    w->title[o++] = ch;
                }
                w->title[o] = 0;
            }
            break;
        case BKM_BUFFER:
            if (w && fd >= 0 && m.a[2] > 0 && m.a[3] > 0) {
                unbuffer(w);
                void *p = mmap(0, (size_t)m.a[2] * (size_t)m.a[3] * 4, PROT_READ, MAP_SHARED, fd, 0);
                if (p != MAP_FAILED) {
                    w->px = p;
                    w->w = m.a[2];
                    w->h = m.a[3];
                }
            }
            break;
        case BKM_STATE:
            if (w)
                fprintf(stderr, "not-ppm: state %s %d\n", w->title, m.kind);
            break;
        case BKM_SHAPE:                 /* (logged: the rectangles' count, their bounding box) */
            if (w) {
                int32_t b[4] = { 0, 0, 0, 0 };
                uint32_t n = m.len / 16;
                for (uint32_t i = 0; i < n; i++) {
                    const int32_t *r = (const int32_t *)(buf + i * 16);
                    if (!i || r[0] < b[0]) b[0] = r[0];
                    if (!i || r[1] < b[1]) b[1] = r[1];
                    if (!i || r[2] > b[2]) b[2] = r[2];
                    if (!i || r[3] > b[3]) b[3] = r[3];
                }
                fprintf(stderr, "not-ppm: shape %s %u %d,%d-%d,%d\n", w->title, n, b[0], b[1], b[2], b[3]);
            }
            break;
        case BKM_ABOVE:
            if (w)
                fprintf(stderr, "not-ppm: above %s %d\n", w->title, m.kind);
            break;
        case BKM_CURSOR:
            if (w)
                fprintf(stderr, "not-ppm: cursor %s %.*s\n", w->title, (int)m.len, buf);
            break;
        case BKM_FOCUS:
            if (w)
                fprintf(stderr, "not-ppm: activate %s\n", w->title);
            break;
        case BKM_WARP:
            fprintf(stderr, "not-ppm: warp %d %d\n", m.a[0], m.a[1]);
            break;
        case BKM_PRESENT:
            if (w && w->px)
                write_ppm(w);
            break;
        case BKM_FILEDIALOG: {          /* (logged: title, directory, name, filters; answered by the test) */
            fprintf(stderr, "not-ppm: file dialog %s flags %d filter %d:", m.kind == 4 ? "message" : m.kind == 3 ? "colour" : m.kind == 2 ? "folder" : m.kind ? "save" : "open",
                    m.a[0], m.a[1]);
            for (uint32_t at = 0; at < m.len; at += (uint32_t)strnlen(buf + at, m.len - at) + 1)
                fprintf(stderr, " \"%.*s\"", (int)strnlen(buf + at, m.len - at), buf + at);
            fprintf(stderr, "\n");
            chooser = m.id;
            chooser_kind = m.kind;
            const char *e = getenv("NOT_PPM_CHOOSER");
            if (!e || strcmp(e, "wait"))
                choose(2, "");          /* (no chooser: comdlg32's own dialog) */
            break;
        }
        case BKM_SYNC: {
            struct bkmsg r = { BKM_SYNC, 0, m.id, 0, { 0, 0, 0, 0 }, 0, 0 };
            if (send(3, &r, sizeof r, MSG_NOSIGNAL) != (ssize_t)sizeof r)
                return 0;
            break;
        }
        }
        if (fd >= 0)
            close(fd);
    }
}

/* not-x11's test (ticket 0084, M4 step 6): this program plays NOT's side
   of backend_proto.h against the helper, on a running X server ($DISPLAY,
   Xvfb in tools/not-x11-test.sh), and reads the screen back (xwd | convert):
   a window where it was put, its pixels from shared memory, a partial
   present, a popup owned by it, the window gone after DESTROY, the helper
   ending when its socket closes.
     cc -O2 -I not -o not-x11-test tools/not-x11-test.c; not-x11-test HELPER */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "backend_proto.h"

static int sock, fails;
static void key_with(int held, int keycode, uint32_t *vk, uint32_t *ch);

static void sh(const char *cmd)
{
    if (system(cmd))
        printf("not-x11-test: (%s failed)\n", cmd);
}

static void sendm(uint32_t type, uint64_t id, uint64_t owner, int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t kind,
                  const char *data, int fd)
{
    struct bkmsg m = { type, data ? (uint32_t)strlen(data) : 0, id, owner, { a0, a1, a2, a3 }, kind, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { (void *)data, m.len } };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    struct msghdr h = { 0, 0, v, m.len ? 2 : 1, 0, 0, 0 };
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
    if (sendmsg(sock, &h, 0) != (ssize_t)(sizeof m + m.len)) {
        perror("send");
        exit(1);
    }
}

/* the helper's next message of that type (others, the helper's own say (WORKAREA, FOCUS, CONFIGURE): skipped);
   its body into body (n bytes room); its length */
static uint8_t keymap_last[BKM_MAX];   /* (the last BKM_KEYMAP's body, kept as it passes) */
static uint32_t keymap_n;

/* the last keymap's key at scan code sc: its VK, its unshifted and shifted characters; 0: not in it */
static int keymap_key(uint32_t sc, uint32_t *vk, uint32_t *c0, uint32_t *c1)
{
    for (uint32_t at = 0; at + 20 <= keymap_n; at += 20)
        if (keymap_last[at] == sc) {
            *vk = keymap_last[at + 1];
            memcpy(c0, keymap_last + at + 4, 4);
            memcpy(c1, keymap_last + at + 8, 4);
            return 1;
        }
    return 0;
}

static uint32_t wait_for(uint32_t type, struct bkmsg *r, char *body, size_t n)
{
    char skip[BKM_MAX];
    for (;;) {
        if (recv(sock, r, sizeof *r, MSG_WAITALL) != (ssize_t)sizeof *r || r->len > sizeof skip ||
            (r->len && recv(sock, skip, r->len, MSG_WAITALL) != (ssize_t)r->len)) {
            fprintf(stderr, "not-x11-test: the helper went\n");
            exit(1);
        }
        if (r->type == BKM_KEYMAP) {
            memcpy(keymap_last, skip, r->len);
            keymap_n = r->len;
        }
        if (r->type == type) {
            if (body && n)
                memcpy(body, skip, r->len < n ? r->len : n);
            return r->len;
        }
    }
}

/* the helper's next BKM_CLIP: its text (from the fd) into t; its length (-1: none, or no fd) */
static char *clip_all;                  /* (the last text or image whole, however long; its kind) */
static size_t clip_all_n;
static int clip_kind, clip_add;

static int wait_clip(char *t, size_t n)
{
    for (;;) {
        struct bkmsg r;
        char skip[BKM_MAX];
        union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
        struct iovec v = { &r, sizeof r };
        struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
        if (recvmsg(sock, &h, MSG_WAITALL) != (ssize_t)sizeof r || r.len > sizeof skip ||
            (r.len && recv(sock, skip, r.len, MSG_WAITALL) != (ssize_t)r.len)) {
            fprintf(stderr, "not-x11-test: the helper went\n");
            exit(1);
        }
        int fd = -1;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
                memcpy(&fd, CMSG_DATA(c), sizeof fd);
        if (r.type != BKM_CLIP) {
            if (fd >= 0)
                close(fd);
            continue;
        }
        clip_kind = r.kind, clip_add = r.a[1];
        free(clip_all);
        clip_all = fd >= 0 && r.a[0] >= 0 ? malloc((size_t)r.a[0] + 1) : 0;
        clip_all_n = clip_all && pread(fd, clip_all, (size_t)r.a[0], 0) == r.a[0] ? (size_t)r.a[0] : 0;
        if (clip_all)
            clip_all[clip_all_n] = 0;
        int len = clip_all && clip_all_n < n ? (int)clip_all_n : -1;
        if (fd >= 0)
            close(fd);
        if (len >= 0)
            memcpy(t, clip_all, (size_t)len + 1);
        return len;
    }
}

/* NOT's clipboard text offered (0: none any more) */
static void clip_offer(const char *t)
{
    int fd = t ? memfd_create("clip", 0) : -1;
    if (t && (fd < 0 || write(fd, t, strlen(t)) != (ssize_t)strlen(t))) {
        perror("memfd");
        exit(1);
    }
    sendm(BKM_CLIP, 0, 0, t ? (int32_t)strlen(t) : 0, 0, 0, 0, t ? 1 : 0, 0, fd);
    if (fd >= 0)
        close(fd);
}

/* NOT's clipboard image (a PNG's bytes) offered; add: with the text just offered */
static void clip_offer_img(const char *p, size_t n, int add)
{
    int fd = memfd_create("clipimg", 0);
    if (fd < 0 || write(fd, p, n) != (ssize_t)n) {
        perror("memfd");
        exit(1);
    }
    sendm(BKM_CLIP, 0, 0, (int32_t)n, add, 0, 0, 2, 0, fd);
    close(fd);
}

/* a command's output's first line (its \n cut) */
static void run_line(const char *cmd, char *o, size_t n)
{
    FILE *p = popen(cmd, "r");
    o[0] = 0;
    if (p) {
        if (!fgets(o, (int)n, p))
            o[0] = 0;
        pclose(p);
    }
    o[strcspn(o, "\n")] = 0;
}

static void sync_(void)
{
    static uint64_t cookie;
    sendm(BKM_SYNC, ++cookie, 0, 0, 0, 0, 0, 0, 0, -1);
    struct bkmsg r;
    wait_for(BKM_SYNC, &r, 0, 0);
    if (r.id != cookie) {
        fprintf(stderr, "not-x11-test: no SYNC answer\n");
        exit(1);
    }
}

/* a file chooser asked for (BKM_FILEDIALOG: title, directory, name, filters) and its answer: kind, the paths
   (each ending in 0, as one string with "|" between) */
static int choose(int save, uint64_t owner, const char *title, const char *dir, const char *drive, char *paths, size_t n)
{
    static uint64_t cookie = 100;
    char body[512];
    int k = snprintf(body, sizeof body, "%s%c%s%c%c%s%c%s%c", title, 0, dir, 0, 0, "Text files (*.txt)", 0,
                     "*.txt;*.log", 0);
    struct bkmsg m = { BKM_FILEDIALOG, (uint32_t)k, ++cookie, owner, { 0, 1, 0, 0 }, save, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { body, (size_t)k } };
    struct msghdr h = { 0, 0, v, 2, 0, 0, 0 };
    if (drive)
        if (system(drive)) {            /* (the chooser's user, in the background) */
        }
    if (sendmsg(sock, &h, 0) != (ssize_t)(sizeof m + (size_t)k))
        exit(1);
    struct bkmsg r;
    char got[BKM_MAX] = "";
    uint32_t len = wait_for(BKM_FILEDIALOG, &r, got, sizeof got - 1);
    size_t o = 0;
    for (uint32_t at = 0; at < len && o + 2 < n; at += (uint32_t)strlen(got + at) + 1)
        o += (size_t)snprintf(paths + o, n - o, "%s%s", o ? "|" : "", got + at);
    paths[o] = 0;
    return r.id == cookie ? r.kind : -1;
}

/* a colour or message box asked (BKM_FILEDIALOG kind 3 or 4: two strings, a[0] the style) and answered: its kind;
   body as text, a[0] in *a0 */
static int ask2(int kind, const char *s0, const char *s1, int style, const char *drive, char *body, size_t n, int *a0)
{
    static uint64_t cookie = 900;
    char b[512];
    int k = snprintf(b, sizeof b, "%s%c%s%c", s0, 0, s1, 0);
    struct bkmsg m = { BKM_FILEDIALOG, (uint32_t)k, ++cookie, 0x10022, { style, 0, 0, 0 }, kind, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { b, (size_t)k } };
    struct msghdr h = { 0, 0, v, 2, 0, 0, 0 };
    if (drive)
        if (system(drive)) {
        }
    if (sendmsg(sock, &h, 0) != (ssize_t)(sizeof m + (size_t)k))
        exit(1);
    struct bkmsg r;
    char got[BKM_MAX] = "";
    alarm(30);                          /* (a dialog nobody answers: the test ends, it does not hang) */
    uint32_t len = wait_for(BKM_FILEDIALOG, &r, got, sizeof got - 1);
    alarm(0);
    snprintf(body, n, "%.*s", (int)strnlen(got, len), got);
    *a0 = r.a[0];
    return r.id == cookie ? r.kind : -1;
}

/* the helper's next BKM_LAYOUT told that (body, active group), others skipped; 5 s at most */
static int wait_layout(const char *want, int group)
{
    struct bkmsg r;
    char b[256];
    alarm(5);
    for (;;) {
        memset(b, 0, sizeof b);
        wait_for(BKM_LAYOUT, &r, b, sizeof b - 1);
        if (!strcmp(b, want) && r.kind == group) {
            alarm(0);
            return 1;
        }
        printf("not-x11-test: (layout told: \"%s\" group %d)\n", b, r.kind);
    }
}

/* a key pressed by its keycode (its place; held: a modifier's first, 0 none): the helper's BKM_KEY (its down):
   virtual key, character */
static void key_by_place(int keycode, uint32_t *vk, uint32_t *ch)
{
    key_with(0, keycode, vk, ch);
}

static void key_with(int held, int keycode, uint32_t *vk, uint32_t *ch)
{
    char cmd[512];
    if (held)
        snprintf(cmd, sizeof cmd, "%s key %d %d", getenv("XKEYMINI"), held, keycode);
    else
        snprintf(cmd, sizeof cmd, "%s key %d", getenv("XKEYMINI"), keycode);
    struct bkmsg r;
    sh(cmd);
    alarm(5);
    do
        wait_for(BKM_KEY, &r, 0, 0);
    while (r.kind != 1 || r.a[1] != keycode - 8);
    alarm(0);
    *vk = (uint32_t)r.a[0], *ch = (uint32_t)r.a[2];
}

static void check(const char *what, int ok)
{
    printf("not-x11-test: %s%s\n", ok ? "" : "FAIL ", what);
    fails += !ok;
}

/* the screen's pixel at x,y as RRGGBB, waiting up to 2 s for want */
static void expect(const char *what, int x, int y, const char *want)
{
    char cmd[256], got[32] = "";
    snprintf(cmd, sizeof cmd, "xwd -root -silent | convert xwd:- -format '%%[hex:p{%d,%d}]' info: 2>/dev/null", x, y);
    for (int i = 0; i < 20; i++) {
        sync_();
        FILE *p = popen(cmd, "r");
        got[0] = 0;
        if (p) {
            if (!fgets(got, sizeof got, p))
                got[0] = 0;
            pclose(p);
        }
        got[strcspn(got, "\n")] = 0;
        if (!strcasecmp(got, want))
            break;
        usleep(100000);
    }
    if (strcasecmp(got, want)) {
        printf("not-x11-test: FAIL %s: %d,%d is %s, not %s\n", what, x, y, got, want);
        fails++;
    } else
        printf("not-x11-test: %s\n", what);
}

static uint32_t *buffer(int w, int h, int *fd)
{
    *fd = memfd_create("test-surface", MFD_CLOEXEC);
    if (*fd < 0 || ftruncate(*fd, (off_t)w * h * 4) < 0)
        exit(1);
    uint32_t *p = mmap(0, (size_t)w * h * 4, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, 0);
    if (p == MAP_FAILED)
        exit(1);
    return p;
}

static void rect(uint32_t *px, int stride, int l, int t, int r, int b, uint32_t c)
{
    for (int y = t; y < b; y++)
        for (int x = l; x < r; x++)
            px[y * stride + x] = c;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   /* (each check's line out as it comes: a hang still shows how far) */
    int sv[2];
    if (argc < 2 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
        return 2;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(sv[1], 3);
        execl(argv[1], argv[1], "", (char *)0);
        _exit(127);
    }
    close(sv[1]);
    sock = sv[0];
    struct bkmsg hello;
    if (recv(sock, &hello, sizeof hello, MSG_WAITALL) != (ssize_t)sizeof hello || hello.type != BKM_HELLO) {
        printf("not-x11-test: FAIL no hello\n");
        return 1;
    }
    printf("not-x11-test: hello, capabilities %d\n", hello.a[0]);
    if (getenv("XKEYMINI"))
        check("keyboard layout told at the start", wait_layout("us\n", 0));

    int fd, pfd;
    uint32_t *px = buffer(200, 150, &fd);
    rect(px, 200, 0, 0, 200, 150, 0xFFFFFF);
    rect(px, 200, 20, 30, 60, 50, 0xFF0000);
    sendm(BKM_CREATE, 0x10022, 0, 50, 40, 200, 150, 0, 0, -1);
    sendm(BKM_TITLE, 0x10022, 0, 0, 0, 0, 0, 0, "paint \xe2\x80\x94 NOT", -1);
    sendm(BKM_BUFFER, 0x10022, 0, 0, 0, 200, 150, 0, 0, fd);
    close(fd);
    sendm(BKM_SHOW, 0x10022, 0, 0, 0, 0, 0, 1, 0, -1);
    sendm(BKM_PRESENT, 0x10022, 0, 0, 0, 200, 150, 0, 0, -1);
    expect("window at its place, white", 50 + 5, 40 + 5, "FFFFFF");
    expect("its red rectangle", 50 + 20, 40 + 30, "FF0000");
    expect("the rectangle's far edge exact", 50 + 60, 40 + 50, "FFFFFF");
    rect(px, 200, 100, 60, 140, 90, 0x0000FF);
    sendm(BKM_PRESENT, 0x10022, 0, 100, 60, 140, 90, 0, 0, -1);
    expect("a partial present: blue", 50 + 120, 40 + 75, "0000FF");
    expect("the rest kept: red", 50 + 30, 40 + 35, "FF0000");
    uint32_t *pp = buffer(50, 50, &pfd);
    rect(pp, 50, 0, 0, 50, 50, 0x00FF00);
    sendm(BKM_CREATE, 0x10024, 0x10022, 230, 170, 50, 50, 1, 0, -1);
    sendm(BKM_BUFFER, 0x10024, 0, 0, 0, 50, 50, 0, 0, pfd);
    close(pfd);
    sendm(BKM_SHOW, 0x10024, 0, 0, 0, 0, 0, 1, 0, -1);
    sendm(BKM_PRESENT, 0x10024, 0, 0, 0, 50, 50, 0, 0, -1);
    expect("a popup past its owner's edge, green", 270, 210, "00FF00");
    sendm(BKM_SHOW, 0x10022, 0, 0, 0, 0, 0, 0, 0, -1);
    expect("hidden: the root shows", 50 + 5, 40 + 5, "000000");
    sendm(BKM_SHOW, 0x10022, 0, 0, 0, 0, 0, 1, 0, -1);
    expect("shown again, redrawn from memory (Expose)", 50 + 120, 40 + 75, "0000FF");
    /* the file chooser: $NOT_FILE_CHOOSER (not-x11-test.sh's script: its answer from $CHOOSER_MODE's file) */
    const char *mode = getenv("CHOOSER_MODE"), *argsf = getenv("CHOOSER_ARGS");
    if (mode && argsf) {
        char paths[1024], args[1024] = "";
        FILE *f = fopen(mode, "w");
        fputs("/etc/hostname\n/etc/passwd\n", f);
        fclose(f);
        int k = choose(0, 0x10022, "Pick", "/etc", 0, paths, sizeof paths);
        check("file chooser: its answer, the paths", k == 0 && !strcmp(paths, "/etc/hostname|/etc/passwd"));
        f = fopen(argsf, "r");
        size_t got = f ? fread(args, 1, sizeof args - 1, f) : 0;
        args[got] = 0;
        if (f)
            fclose(f);
        check("file chooser: asked as its contract says (open, title, directory, name, the filter; the owner's X window)",
              !strncmp(args, "open\nPick\n/etc\n\nText files (*.txt)|*.txt *.log\nparent 0x", 56));
        f = fopen(mode, "w");
        fputs("cancel\n", f);
        fclose(f);
        k = choose(1, 0, "Save it", "/tmp", 0, paths, sizeof paths);
        check("file chooser: cancelled", k == 1 && !paths[0]);
        f = fopen(mode, "w");               /* (a folder: kind 2, "folder" in the contract; 0122) */
        fputs("/etc\n", f);
        fclose(f);
        k = choose(2, 0, "A folder", "/usr", 0, paths, sizeof paths);
        f = fopen(argsf, "r");
        got = f ? fread(args, 1, sizeof args - 1, f) : 0;
        args[got] = 0;
        if (f)
            fclose(f);
        check("file chooser: a folder (asked as \"folder\", no filters)", k == 0 && !strcmp(paths, "/etc") &&
              !strncmp(args, "folder\nA folder\n/usr\n\n", 22) && !strstr(args, "*.txt"));
        f = fopen(mode, "w");
        fputs("pass\n", f);
        fclose(f);
        {                               /* (a colour, a message box: the custom one's contract; 0122) */
            char body[64];
            int a0 = 0;
            f = fopen(mode, "w");
            fputs("#336699\n", f);
            fclose(f);
            k = ask2(3, "Pick colour", "#102030", 0, 0, body, sizeof body, &a0);
            f = fopen(argsf, "r");
            got = f ? fread(args, 1, sizeof args - 1, f) : 0;
            args[got] = 0;
            if (f)
                fclose(f);
            check("colour: the custom one asked (color, title, the colour) and answered", k == 0 &&
                  !strcmp(body, "#336699") && !strncmp(args, "color\nPick colour\n#102030\n", 26));
            f = fopen(mode, "w");
            fputs("7\n", f);
            fclose(f);
            k = ask2(4, "Cap", "Text here", 0x24 /* MB_YESNO | MB_ICONQUESTION */, 0, body, sizeof body, &a0);
            f = fopen(argsf, "r");
            got = f ? fread(args, 1, sizeof args - 1, f) : 0;
            args[got] = 0;
            if (f)
                fclose(f);
            check("message box: the custom one asked (message, caption, text, style) and its button: IDNO",
                  k == 0 && a0 == 7 && !strncmp(args, "message\nCap\nText here\n36\n", 25));
            f = fopen(mode, "w");
            fputs("cancel\n", f);
            fclose(f);
            k = ask2(4, "Cap", "Closed", 3 /* MB_YESNOCANCEL */, 0, body, sizeof body, &a0);
            check("message box: closed is its Cancel (IDCANCEL)", k == 0 && a0 == 2);
            f = fopen(mode, "w");
            fputs("pass\n", f);            /* (what follows: the first declines) */
            fclose(f);
        }
        const char *mctl = getenv("MOCK_CTL"), *mlog = getenv("MOCK_LOG");
        if (mctl && mlog) {             /* (the portal next: not-portal and the mock portal on a private bus; 0122) */
            f = fopen(mctl, "w");
            fputs("choose\nfile:///etc/host%6Eame\n", f);
            fclose(f);
            k = choose(0, 0x10022, "Portal pick", "/etc", 0, paths, sizeof paths);
            check("file chooser: the desktop portal, when the first declines", k == 0 && !strcmp(paths, "/etc/hostname"));
            char lg[4096] = "";
            f = fopen(mlog, "r");
            size_t ln = f ? fread(lg, 1, sizeof lg - 1, f) : 0;
            lg[ln] = 0;
            if (f)
                fclose(f);
            check("file chooser: the portal asked (OpenFile, the title, the owner as x11:..., the filter)",
                  strstr(lg, "\"OpenFile\"") && strstr(lg, "\"Portal pick\"") && strstr(lg, "\"x11:") &&
                  strstr(lg, "\"*.log\""));
            f = fopen(mctl, "w");
            fputs("fail\n", f);          /* (zenity's part: the portal declines) */
            fclose(f);
        } else
            printf("not-x11-test: (no mock portal: the portal's part skipped)\n");
        if (!system("command -v zenity >/dev/null && command -v xdotool >/dev/null")) {
            /* (zenity: the next one tried; its user types a path into GTK's location bar) */
            /* (and the window it is kept over: its WM_TRANSIENT_FOR, NOT's owner window, WM_CLASS "not") */
            const char *tf = getenv("CHOOSER_TRANSIENT");
            k = choose(0, 0x10022, "Zenity pick", "/etc", "(w=$(xdotool search --sync --onlyvisible --name '^Zenity pick$' | head -1); "
                       "t=$(xprop -id $w WM_TRANSIENT_FOR | sed -n 's/.*# //p'); "
                       "{ [ -n \"$t\" ] && xprop -id $t WM_CLASS; } > \"$CHOOSER_TRANSIENT\" 2>&1; "
                       "sleep 1; xdotool windowfocus --sync $w; xdotool key --window $w ctrl+l; "
                       "xdotool type --window $w --delay 30 /etc/hostname; sleep 0.5; xdotool key --window $w Return) "
                       ">/dev/null 2>&1 &", paths, sizeof paths);
            check("file chooser: zenity, when the first declines", k == 0 && !strcmp(paths, "/etc/hostname"));
            char tc[256] = "";
            FILE *t = tf ? fopen(tf, "r") : 0;
            size_t tn = t ? fread(tc, 1, sizeof tc - 1, t) : 0;
            tc[tn] = 0;
            if (t)
                fclose(t);
            check("file chooser: kept over its owner (WM_TRANSIENT_FOR: NOT's window)", strstr(tc, "\"not\"") != 0);
            {                           /* (zenity's message box and colour chooser, Return pressed: 0122) */
                char body[64];
                int a0 = 0;
                k = ask2(4, "Zenity box", "Yes, no or cancel?", 3, "(w=$(xdotool search --sync --onlyvisible --name "
                         "'^Zenity box$' | head -1); sleep 1; xdotool windowfocus --sync $w; xdotool key --window $w "
                         "Return) >/dev/null 2>&1 &", body, sizeof body, &a0);
                check("message box: zenity's, its first button (IDYES)", k == 0 && a0 == 6);
                /* (zenity's colour chooser not driven here: GTK's takes no Return; its answers' forms are
                   tools/hostdlg-test.c's) */
            }
        } else
            printf("not-x11-test: (no zenity or xdotool: that part skipped)\n");
    }
    const char *xc = getenv("XCLIPMINI");     /* the clipboard both ways, xclipmini the host's program */
    if (xc) {
        char cmd[512], got[256], line[256];
        snprintf(cmd, sizeof cmd, "%s set 'from the host ä' &", xc);
        if (system(cmd) != 0)
            fails++;
        int n = wait_clip(got, sizeof got);
        check("clipboard: the host's text came (XFIXES: its owner changed)", n >= 0 && !strcmp(got, "from the host ä"));
        clip_offer("from NOT é\nline two");
        sync_();
        snprintf(cmd, sizeof cmd, "%s get | head -c 200 | tr '\\n' '|'", xc);
        run_line(cmd, line, sizeof line);
        check("clipboard: NOT's text given to a host program (UTF8_STRING)", !strcmp(line, "from NOT é|line two|"));
        snprintf(cmd, sizeof cmd, "%s get STRING | head -1 | od -An -tx1 | tr -d ' \\n'", xc);
        run_line(cmd, line, sizeof line);
        check("clipboard: as STRING, Latin-1", !strcmp(line, "66726f6d204e4f5420e90a"));
        snprintf(cmd, sizeof cmd, "%s get TARGETS >/dev/null && %s set 'second' &", xc, xc);
        if (system(cmd) != 0)
            fails++;
        n = wait_clip(got, sizeof got);
        check("clipboard: ours taken by the host: its text came", n >= 0 && !strcmp(got, "second"));
        snprintf(cmd, sizeof cmd, "%s setbig 300000 &", xc);   /* (a large one: INCR's pieces) */
        if (system(cmd) != 0)
            fails++;
        wait_clip(got, sizeof got);
        check("clipboard: the host's large text came in INCR's pieces",
              clip_all_n == 300000 && !strncmp(clip_all, "line 1\nline 2\n", 14) && strstr(clip_all, "\nline 20000\n"));
        if (clip_all_n != 300000)
            printf("not-x11-test: (large: %zu bytes)\n", clip_all_n);
        const char *im = getenv("CLIPIMG");     /* images: image/png both ways */
        FILE *imf = im ? fopen(im, "rb") : 0;
        static char img[1 << 20];
        size_t imn = imf ? fread(img, 1, sizeof img, imf) : 0;
        if (imf)
            fclose(imf);
        if (imn) {
            snprintf(cmd, sizeof cmd, "%s setimg %s &", xc, im);
            if (system(cmd) != 0)
                fails++;
            wait_clip(got, sizeof got);
            check("clipboard: the host's image came (TARGETS, then image/png in INCR's pieces)",
                  clip_kind == 2 && !clip_add && clip_all_n == imn && !memcmp(clip_all, img, imn));
            if (clip_kind != 2 || clip_all_n != imn)
                printf("not-x11-test: (image: kind %d, %zu of %zu bytes)\n", clip_kind, clip_all_n, imn);
            clip_offer("with a picture");
            clip_offer_img(img, imn, 1);
            sync_();
            snprintf(cmd, sizeof cmd, "%s get image/png | head -c %zu | cmp -s - %s && echo same; %s get", xc, imn, im, xc);
            FILE *pp = popen(cmd, "r");
            char l1[64] = "", l2[64] = "";
            if (pp) {
                if (!fgets(l1, sizeof l1, pp) || !fgets(l2, sizeof l2, pp))
                    l2[0] = 0;
                pclose(pp);
            }
            check("clipboard: NOT's image and text given to host programs (image/png, UTF8_STRING)",
                  !strcmp(l1, "same\n") && !strcmp(l2, "with a picture\n"));
        } else
            printf("not-x11-test: (no image: that part skipped)\n");
        clip_offer("again");
        sync_();
        clip_offer(0);
        sync_();
        snprintf(cmd, sizeof cmd, "%s get", xc);
        run_line(cmd, line, sizeof line);
        check("clipboard: no text any more: no owner", !strcmp(line, "none"));
    }
    if (getenv("XKEYMINI")) {           /* the host's keyboard layouts: names, the group switched, keys by place */
        char cmd[512];
        uint32_t vk, ch;
        snprintf(cmd, sizeof cmd, "%s at 120 100", getenv("XKEYMINI"));     /* (the pointer in it: its keys) */
        sh(cmd);
        sh("setxkbmap -layout us,de -variant ,nodeadkeys");
        check("keyboard: layouts told (us,de; de's variant)", wait_layout("us,de\n,nodeadkeys", 0));
        snprintf(cmd, sizeof cmd, "%s group 1", getenv("XKEYMINI"));
        sh(cmd);
        check("keyboard: the host's switch told (group 1)", wait_layout("us,de\n,nodeadkeys", 1));
        uint32_t kv, k0, k1;
        check("keyboard: German's keymap told (Z at 0x15, u diaeresis at 0x1A)",
              keymap_key(0x15, &kv, &k0, &k1) && kv == 'Z' && k0 == 'z' && k1 == 'Z' &&
              keymap_key(0x1A, &kv, &k0, &k1) && k0 == 0xFC && k1 == 0xDC);
        key_by_place(29, &vk, &ch);         /* (US English's Y: German's Z) */
        printf("not-x11-test: German's key 29: vk %#x char %#x\n", vk, ch);
        check("keyboard: the second layout's key (German z)", vk == 'Z' && ch == 'z');
        key_by_place(34, &vk, &ch);         /* (US English's [: German's u diaeresis, a virtual key by its place) */
        printf("not-x11-test: German's key 34: vk %#x char %#x\n", vk, ch);
        check("keyboard: German's u diaeresis", vk && ch == 0xFC);
        key_with(108, 26, &vk, &ch);        /* (AltGr in the second group: the core mapping loses its level) */
        printf("not-x11-test: us,de group 1 AltGr+e: vk %#x char %#x\n", vk, ch);
        check("keyboard: the second group's AltGr level (German euro sign)", ch == 0x20AC);
        key_with(50, 34, &vk, &ch);         /* (shift: capital u diaeresis) */
        check("keyboard: shifted (German U diaeresis)", ch == 0xDC);
        snprintf(cmd, sizeof cmd, "%s group 0", getenv("XKEYMINI"));
        sh(cmd);
        check("keyboard: switched back (group 0)", wait_layout("us,de\n,nodeadkeys", 0));
        key_by_place(29, &vk, &ch);
        check("keyboard: the first layout's key (US y)", vk == 'Y' && ch == 'y');
        sh("setxkbmap -layout de -option lv3:ralt_switch");     /* (AltGr: right Alt, level 3) */
        check("keyboard: German alone told", wait_layout("de\n", 0));
        key_with(108, 26, &vk, &ch);        /* (AltGr, German's e: the euro sign) */
        printf("not-x11-test: German's AltGr+e: vk %#x char %#x\n", vk, ch);
        check("keyboard: AltGr's level (German euro sign)", vk == 'E' && ch == 0x20AC);
        key_with(108, 24, &vk, &ch);        /* (AltGr, German's q: @) */
        printf("not-x11-test: German's AltGr+q: vk %#x char %#x\n", vk, ch);
        check("keyboard: AltGr's level (German at sign)", vk == 'Q' && ch == '@');
        sh("setxkbmap -option");
        sh("setxkbmap -layout ru");
        check("keyboard: Russian told", wait_layout("ru\n", 0));
        check("keyboard: Russian's keymap told (short i at 0x10, VK_Q)",
              keymap_key(0x10, &kv, &k0, &k1) && kv == 'Q' && k0 == 0x439 && k1 == 0x419);
        key_by_place(24, &vk, &ch);         /* (US English's Q: Russian's short i) */
        printf("not-x11-test: Russian's key 24: vk %#x char %#x\n", vk, ch);
        check("keyboard: a Cyrillic letter, its virtual key by place (VK_Q)", vk == 'Q' && ch == 0x439);
        key_with(50, 24, &vk, &ch);
        check("keyboard: its capital", vk == 'Q' && ch == 0x419);
        sh("setxkbmap -layout us");
        check("keyboard: back to US English", wait_layout("us\n", 0));
    }
    sendm(BKM_DESTROY, 0x10022, 0, 0, 0, 0, 0, 0, 0, -1);
    sendm(BKM_DESTROY, 0x10024, 0, 0, 0, 0, 0, 0, 0, -1);
    expect("destroyed: the root shows", 50 + 20, 40 + 30, "000000");
    close(sock);
    int st = -1;
    waitpid(pid, &st, 0);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        printf("not-x11-test: socket closed: the helper ended\n");
    else {
        printf("not-x11-test: FAIL helper status %#x\n", st);
        fails++;
    }
    printf("not-x11-test: %s\n", fails ? "FAILED" : "PASS");
    return fails != 0;
}

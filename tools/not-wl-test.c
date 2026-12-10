/* not-wl-test: NOT's side of backend_proto.h, driving not-wl (ticket 0084 M4) on a Wayland compositor, run by
   tools/notwltest.sh in the VM: its HELLO (no BK_CAN_POSITION), a window made, its pixels given and presented,
   SYNC answered (the frame on the screen: the screen dump checks it, a green square), a shape and a warp taken,
   the file chooser through $NOT_FILE_CHOOSER (a path chosen; cancelled), the window gone and the helper still
   answering. Prints "notwl: helper: ..." lines; exit 0 when all were right.
     not-wl-test /path/to/not-wl */
#define _GNU_SOURCE
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "backend_proto.h"

static int s, bad;

static void put(uint32_t type, uint64_t id, uint64_t owner, int32_t a0, int32_t a1, int32_t a2, int32_t a3,
                int32_t kind, const void *body, uint32_t len, int fd)
{
    struct bkmsg m = { type, len, id, owner, { a0, a1, a2, a3 }, kind, 0 };
    struct iovec v[2] = { { &m, sizeof m }, { (void *)body, len } };
    char cb[CMSG_SPACE(sizeof(int))];
    struct msghdr h = { .msg_iov = v, .msg_iovlen = len ? 2 : 1 };
    if (fd >= 0) {
        h.msg_control = cb, h.msg_controllen = sizeof cb;
        struct cmsghdr *c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    sendmsg(s, &h, MSG_NOSIGNAL);
}

/* the next message of that type (others skipped), within ms; its body into body */
static int get(uint32_t type, struct bkmsg *m, char *body, int ms)
{
    for (;;) {
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, ms) != 1)
            return 0;
        if (recv(s, m, sizeof *m, MSG_WAITALL) != (ssize_t)sizeof *m)
            return 0;
        static char skip[BKM_MAX];
        char *b = body ? body : skip;
        if (m->len && (m->len > BKM_MAX || recv(s, b, m->len, MSG_WAITALL) != (ssize_t)m->len))
            return 0;
        if (m->type == type)
            return 1;
    }
}

/* the next BKM_CLIP's text (its fd's) into t; its length (-1: none in ms) */
static int clip_kind, clip_add;        /* (the last BKM_CLIP's kind, its a[1]) */

static int get_clip(char *t, size_t n, int ms)
{
    for (;;) {
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, ms) != 1)
            return -1;
        struct bkmsg m;
        union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
        struct iovec v = { &m, sizeof m };
        struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
        if (recvmsg(s, &h, MSG_WAITALL) != (ssize_t)sizeof m)
            return -1;
        int fd = -1;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
                memcpy(&fd, CMSG_DATA(c), sizeof fd);
        static char skip[BKM_MAX];
        if (m.len && (m.len > BKM_MAX || recv(s, skip, m.len, MSG_WAITALL) != (ssize_t)m.len))
            return -1;
        if (m.type != BKM_CLIP || fd < 0) {
            if (fd >= 0)
                close(fd);
            continue;
        }
        clip_kind = m.kind, clip_add = m.a[1];
        int len = m.a[0] >= 0 && (size_t)m.a[0] < n ? (int)pread(fd, t, (size_t)m.a[0], 0) : -1;
        close(fd);
        if (len >= 0)
            t[len] = 0;
        return len;
    }
}

/* NOT's text offered (the clipboard) */
static void put_clip(const char *t)
{
    int fd = memfd_create("clip", 0);
    if (fd < 0 || write(fd, t, strlen(t)) != (ssize_t)strlen(t))
        exit(2);
    put(BKM_CLIP, 0, 0, (int32_t)strlen(t), 0, 0, 0, 1, 0, 0, fd);
    close(fd);
}

/* another helper (another program on the host's side): its socket */
static int helper2(const char *path, pid_t *pid)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        return -1;
    if (!(*pid = fork())) {
        dup2(sv[1], 3);
        execl(path, path, "", (char *)0);
        _exit(127);
    }
    close(sv[1]);
    return sv[0];
}

static void check(int ok, const char *what)
{
    printf("notwl: helper: %s%s\n", what, ok ? "" : ": WRONG");
    fflush(stdout);
    bad |= !ok;
}

static int sync_ok(uint64_t cookie)
{
    struct bkmsg m;
    put(BKM_SYNC, cookie, 0, 0, 0, 0, 0, 0, 0, 0, -1);
    return get(BKM_SYNC, &m, 0, 5000) && m.id == cookie;
}

int main(int argc, char **argv)
{
    int sv[2];
    if (argc < 2 || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        return 2;
    pid_t pid = fork();
    if (!pid) {
        dup2(sv[1], 3);
        execl(argv[1], argv[1], "", (char *)0);
        _exit(127);
    }
    close(sv[1]);
    s = sv[0];
    struct bkmsg m;
    static char body[BKM_MAX];
    check(get(BKM_HELLO, &m, 0, 5000) && !(m.a[0] & 1), "hello, positions the compositor's");

    /* a window 200 x 120: green, a white square in it */
    int32_t w = 200, h = 120;
    int fd = memfd_create("notwl", 0);
    if (fd < 0 || ftruncate(fd, (off_t)w * h * 4) < 0)
        return 2;
    uint32_t *px = mmap(0, (size_t)w * h * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++)
        px[i] = (i % w >= 80 && i % w < 120 && i / w >= 40 && i / w < 80) ? 0xFFFFFF : 0x00C000;
    put(BKM_CREATE, 0x1234, 0, 10, 10, w, h, 0 /* BK_TOPLEVEL */, 0, 0, -1);
    put(BKM_TITLE, 0x1234, 0, 0, 0, 0, 0, 0, "not-wl test", 11, -1);
    put(BKM_BUFFER, 0x1234, 0, 0, 0, w, h, 0, 0, 0, fd);
    put(BKM_SHOW, 0x1234, 0, 0, 0, 0, 0, 1, 0, 0, -1);
    put(BKM_PRESENT, 0x1234, 0, 0, 0, w, h, 0, 0, 0, -1);
    check(sync_ok(7), "window shown, synced");
    int32_t shape[2][4] = { { 0, 0, 200, 60 }, { 0, 60, 100, 120 } };
    put(BKM_SHAPE, 0x1234, 0, 0, 0, 0, 0, 0, shape, sizeof shape, -1);
    put(BKM_WARP, 0, 0, 50, 50, 0, 0, 0, 0, 0, -1);
    put(BKM_CURSOR, 0x1234, 0, 0, 0, 0, 0, 0, "xterm", 5, -1);
    check(sync_ok(8), "shape, warp, cursor taken");
    printf("notwl: screen please\n");
    fflush(stdout);
    sleep(4);

    /* the file chooser: $NOT_FILE_CHOOSER answers what $CHOOSER_MODE says */
    const char *mode = getenv("CHOOSER_MODE");
    static const char req[] = "Open\0/tmp\0a.txt\0Text\0*.txt\0All\0*.*";
    FILE *f = mode ? fopen(mode, "w") : 0;
    if (f) {
        fputs("/tmp/chosen.txt\n", f);
        fclose(f);
    }
    put(BKM_FILEDIALOG, 77, 0x1234, 2, 1, 0, 0, 0, req, sizeof req, -1);
    check(get(BKM_FILEDIALOG, &m, body, 10000) && m.id == 77 && m.kind == 0 && m.len >= 16 &&
          !strcmp(body, "/tmp/chosen.txt"), "file chooser: a path chosen");
    f = mode ? fopen(mode, "w") : 0;
    if (f) {
        fputs("cancel\n", f);
        fclose(f);
    }
    put(BKM_FILEDIALOG, 78, 0x1234, 0, 1, 0, 0, 1, req, sizeof req, -1);
    check(get(BKM_FILEDIALOG, &m, body, 10000) && m.id == 78 && m.kind == 1, "file chooser: cancelled");

    /* the clipboard: ours to a second helper (another Wayland program, its window focused), its back to us */
    put_clip("from NOT\nline two");
    check(sync_ok(10), "clipboard: offered");
    pid_t pid2 = -1;
    int s1 = s, s2 = helper2(argv[1], &pid2);
    s = s2;
    int ok2 = get(BKM_HELLO, &m, 0, 5000);
    put(BKM_CREATE, 0x5678, 0, 300, 10, 100, 80, 0, 0, 0, -1);
    put(BKM_BUFFER, 0x5678, 0, 0, 0, w, h, 0, 0, 0, fd);
    put(BKM_SHOW, 0x5678, 0, 0, 0, 0, 0, 1, 0, 0, -1);
    put(BKM_PRESENT, 0x5678, 0, 0, 0, w, h, 0, 0, 0, -1);
    char got[256] = "";
    int n2 = ok2 ? get_clip(got, sizeof got, 8000) : -1;
    check(n2 >= 0 && !strcmp(got, "from NOT\nline two"), "clipboard: ours read by another program (its focus)");
    if (n2 < 0 || strcmp(got, "from NOT\nline two"))
        printf("notwl: helper: (second helper's hello %d; got %d [%s])\n", ok2, n2, got);
    put_clip("from the other");
    static char img[200000], img2[sizeof img + 1];      /* (and an image with it: bytes the helpers pass as they are) */
    for (size_t i = 0; i < sizeof img; i++)
        img[i] = (char)(i * 7 + i / 251);
    int ifd = memfd_create("clipimg", 0);
    if (ifd < 0 || write(ifd, img, sizeof img) != (ssize_t)sizeof img)
        exit(2);
    put(BKM_CLIP, 0, 0, (int32_t)sizeof img, 1, 0, 0, 2, 0, 0, ifd);
    close(ifd);
    sync_ok(11);
    s = s1;                             /* (the other still there: a selection goes with its owner, on Wayland) */
    put(BKM_SHOW, 0x1234, 0, 0, 0, 0, 0, 0, 0, 0, -1);  /* (shown again: the compositor's focus ours, its selection with it) */
    put(BKM_SHOW, 0x1234, 0, 0, 0, 0, 0, 1, 0, 0, -1);
    put(BKM_PRESENT, 0x1234, 0, 0, 0, w, h, 0, 0, 0, -1);
    int n1 = get_clip(got, sizeof got, 8000);
    check(n1 >= 0 && !strcmp(got, "from the other"), "clipboard: the other's read back (focus ours again)");
    if (n1 < 0 || strcmp(got, "from the other"))
        printf("notwl: helper: (got %d [%s])\n", n1, got);
    int k1 = clip_kind, ni = get_clip(img2, sizeof img2, 8000);
    check(k1 == 1 && ni == (int)sizeof img && clip_kind == 2 && clip_add == 1 && !memcmp(img, img2, sizeof img),
          "clipboard: its image with the text (image/png, after it)");
    if (ni != (int)sizeof img || clip_kind != 2)
        printf("notwl: helper: (image: %d bytes, kind %d add %d)\n", ni, clip_kind, clip_add);
    s = s2;
    put(BKM_DESTROY, 0x5678, 0, 0, 0, 0, 0, 0, 0, 0, -1);
    sync_ok(12);
    close(s2);
    if (pid2 > 0) {
        kill(pid2, SIGTERM);
        waitpid(pid2, 0, 0);
    }
    s = s1;

    put(BKM_DESTROY, 0x1234, 0, 0, 0, 0, 0, 0, 0, 0, -1);
    check(sync_ok(9), "window gone, the helper answers");
    close(s);
    int st;
    waitpid(pid, &st, 0);
    check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the helper ends with NOT");
    return bad;
}

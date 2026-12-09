/* not-wl-test: NOT's side of backend_proto.h, driving not-wl (ticket 0084 M4) on a Wayland compositor, run by
   tools/notwltest.sh in the VM: its HELLO (no BK_CAN_POSITION), a window made, its pixels given and presented,
   SYNC answered (the frame on the screen: the screen dump checks it, a green square), a shape and a warp taken,
   the file chooser through $NOT_FILE_CHOOSER (a path chosen; cancelled), the window gone and the helper still
   answering. Prints "notwl: helper: ..." lines; exit 0 when all were right.
     not-wl-test /path/to/not-wl */
#define _GNU_SOURCE
#include <poll.h>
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

    put(BKM_DESTROY, 0x1234, 0, 0, 0, 0, 0, 0, 0, 0, -1);
    check(sync_ok(9), "window gone, the helper answers");
    close(s);
    int st;
    waitpid(pid, &st, 0);
    check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the helper ends with NOT");
    return bad;
}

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

static void sync_(void)
{
    static uint64_t cookie;
    sendm(BKM_SYNC, ++cookie, 0, 0, 0, 0, 0, 0, 0, -1);
    struct bkmsg r;
    if (recv(sock, &r, sizeof r, MSG_WAITALL) != (ssize_t)sizeof r || r.type != BKM_SYNC || r.id != cookie) {
        fprintf(stderr, "not-x11-test: no SYNC answer\n");
        exit(1);
    }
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

/* nntx11drive: NNT's side of nnt-x11's socket (backend_proto.h) on the
   host, for tools/nntx11wmtest.sh: nnt-x11 (argv[1]) runs on fd 3 of a
   socketpair; this makes one top-level window (title "Drive", white,
   100,150 300x200), shows it, then takes commands on stdin and prints what
   nnt-x11 tells, a line each:
     stdin:  state N | above N | warp X Y | place X Y W H | activate | quit
     stdout: hello CAPS | workarea L T R B | configure X Y W H | state N | focus N | close
     cc -O1 -o nntx11drive nntx11drive.c */
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../nnt/backend_proto.h"

static int s;

static void say(uint32_t type, int32_t a0, int32_t a1, int32_t a2, int32_t a3, int32_t kind, const void *data,
                uint32_t len, int fd)
{
    struct bkmsg m = { type, len, 1, 0, { a0, a1, a2, a3 }, kind, 0 };
    char buf[sizeof m + 256];
    memcpy(buf, &m, sizeof m);
    memcpy(buf + sizeof m, data, len);
    struct iovec v = { buf, sizeof m + len };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    struct msghdr h = { 0, 0, &v, 1, 0, 0, 0 };
    if (fd >= 0) {
        h.msg_control = cm.b, h.msg_controllen = sizeof cm.b;
        struct cmsghdr *c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    if (sendmsg(s, &h, MSG_NOSIGNAL) < 0)
        exit(1);
}

int main(int argc, char **argv)
{
    int sv[2];
    if (argc < 2 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv))
        return 2;
    pid_t p = fork();
    if (!p) {
        dup2(sv[1], 3);
        execl(argv[1], argv[1], "", (char *)0);
        _exit(127);
    }
    s = sv[0];
    close(sv[1]);
    setvbuf(stdout, 0, _IOLBF, 0);
    int W = 300, H = 200;
    int fd = memfd_create("drive", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)W * H * 4))
        return 2;
    uint32_t *px = mmap(0, (size_t)W * H * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < W * H; i++)
        px[i] = 0xFFFFFF;
    say(BKM_CREATE, 100, 150, W, H, 0, 0, 0, -1);
    say(BKM_TITLE, 0, 0, 0, 0, 0, "Drive", 5, -1);
    say(BKM_BUFFER, 0, 0, W, H, 0, 0, 0, fd);
    say(BKM_SHOW, 0, 0, 0, 0, 1, 0, 0, -1);
    say(BKM_PRESENT, 0, 0, W, H, 0, 0, 0, -1);
    struct pollfd pf[2] = { { 0, POLLIN, 0 }, { s, POLLIN, 0 } };
    for (;;) {
        if (poll(pf, 2, -1) < 0)
            return 1;
        if (pf[1].revents & (POLLIN | POLLHUP)) {
            struct bkmsg m;
            char data[BKM_MAX];
            if (recv(s, &m, sizeof m, MSG_WAITALL) != (ssize_t)sizeof m ||
                (m.len && (m.len > sizeof data || recv(s, data, m.len, MSG_WAITALL) != (ssize_t)m.len))) {
                printf("helper gone\n");
                return 1;
            }
            switch (m.type) {
            case BKM_HELLO: printf("hello %d\n", m.a[0]); break;
            case BKM_WORKAREA: printf("workarea %d %d %d %d\n", m.a[0], m.a[1], m.a[2], m.a[3]); break;
            case BKM_CONFIGURE: printf("configure %d %d %d %d\n", m.a[0], m.a[1], m.a[2], m.a[3]); break;
            case BKM_STATE: printf("state %d\n", m.kind); break;
            case BKM_CLOSE: printf("close\n"); break;
            case BKM_FOCUS: printf("focus %d\n", m.kind); break;
            default: break;             /* (pointer, keys, syncs) */
            }
        }
        if (pf[0].revents & (POLLIN | POLLHUP)) {
            char l[128];
            int a = 0, b = 0, c = 0, d = 0;
            if (!fgets(l, sizeof l, stdin) || !strncmp(l, "quit", 4))
                break;
            if (sscanf(l, "state %d", &a) == 1)
                say(BKM_STATE, 0, 0, 0, 0, a, 0, 0, -1);
            else if (sscanf(l, "above %d", &a) == 1)
                say(BKM_ABOVE, 0, 0, 0, 0, a, 0, 0, -1);
            else if (!strncmp(l, "activate", 8))
                say(BKM_FOCUS, 0, 0, 0, 0, 1, 0, 0, -1);
            else if (sscanf(l, "warp %d %d", &a, &b) == 2)
                say(BKM_WARP, a, b, 0, 0, 0, 0, 0, -1);
            else if (sscanf(l, "place %d %d %d %d", &a, &b, &c, &d) == 4)
                say(BKM_CONFIGURE, a, b, c, d, 0, 0, 0, -1);
        }
    }
    close(s);
    waitpid(p, 0, 0);
    return 0;
}

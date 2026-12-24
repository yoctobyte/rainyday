/* Rainyday: accept of a unix stream connection whose client has already
   closed. The connection is still taken, and the peer is named (AF_UNIX,
   unnamed: length 2), by getpeername too, with its name if it had one. wg probes wireguard-go's UAPI socket with a connect
   and a close; the name was left unwritten, Go's accept failed on family
   0, and wireguard-go shut down. Runs on Linux the same. Prints
   "unixgonetest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("unixgonetest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

int main(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "/tmp/unixgone.%d", (int)getpid());
    unlink(a.sun_path);
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(l, (void *)&a, sizeof a) == 0 && listen(l, 4) == 0, "listen");
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(c, (void *)&a, sizeof a) == 0, "connect");
    close(c);                           /* gone before the accept */
    struct sockaddr_un p;
    memset(&p, 0x55, sizeof p);
    socklen_t pl = sizeof p;
    int s = accept(l, (void *)&p, &pl);
    CHECK(s >= 0, "the closed client's connection accepted");
    CHECK(p.sun_family == AF_UNIX && pl == sizeof(sa_family_t), "named AF_UNIX, unnamed (family %d, length %u)",
          p.sun_family, (unsigned)pl);
    char b;
    CHECK(read(s, &b, 1) == 0, "end of file on it");
    pl = sizeof p;
    CHECK(getpeername(s, (void *)&p, &pl) == 0 && pl == sizeof(sa_family_t), "getpeername: length %u", (unsigned)pl);
    close(s);
    close(l);
    unlink(a.sun_path);

    /* one with a name, that left a message (systemd-coredump to its socket) */
    l = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    CHECK(bind(l, (void *)&a, sizeof a) == 0 && listen(l, 4) == 0, "listen");
    c = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    struct sockaddr_un n = { .sun_family = AF_UNIX, .sun_path = "\0unixgone" };
    CHECK(bind(c, (void *)&n, sizeof(sa_family_t) + 9) == 0 && connect(c, (void *)&a, sizeof a) == 0, "connect");
    CHECK(send(c, "left", 4, 0) == 4, "send");
    s = accept(l, 0, 0);
    for (int i = 0; i < 2; i++) {
        memset(&p, 0, sizeof p);
        pl = sizeof p;
        CHECK(getpeername(s, (void *)&p, &pl) == 0 && pl == sizeof(sa_family_t) + 9 && !memcmp(p.sun_path, "\0unixgone", 9),
              "getpeername, the peer %s: length %u", i ? "gone" : "there", (unsigned)pl);
        close(c);
        c = -1;
    }
    char m[8];
    CHECK(recv(s, m, sizeof m, 0) == 4 && recv(s, m, sizeof m, 0) == 0, "its message, then the end");
    unlink(a.sun_path);
    if (!bad)
        printf("unixgonetest: ok\n");
    return bad;
}

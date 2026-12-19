/* Rainyday: accept of a unix stream connection whose client has already
   closed. The connection is still taken, and the peer is named (AF_UNIX,
   unnamed: length 2). wg probes wireguard-go's UAPI socket with a connect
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
    unlink(a.sun_path);
    if (!bad)
        printf("unixgonetest: ok\n");
    return bad;
}

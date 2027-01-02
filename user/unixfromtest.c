/* unixfromtest: the sender's address recvfrom and recvmsg give on AF_UNIX,
   as Linux (unix_copy_addr): none, length 0, from an unnamed peer (a
   socketpair, stream or datagram; systemd's test-dhcp6-client tells its
   fake network by that) and from an unbound sender to an unconnected
   datagram socket; a connected socket's peer's bound name, its full
   length (2 + path + NUL). Ticket 0070. And a bound sender's name to an
   unconnected datagram socket, which can answer by it, also once the
   sender has closed: it was always none. Passes on Linux. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("unixfromtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static socklen_t from_msg(int fd, struct sockaddr_un *sa)
{
    char b[8];
    struct iovec v = { b, sizeof b };
    struct msghdr m;
    memset(&m, 0, sizeof m);
    memset(sa, 0x55, sizeof *sa);
    m.msg_name = sa;
    m.msg_namelen = sizeof *sa;
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    if (recvmsg(fd, &m, 0) < 0)
        return 9999;
    return m.msg_namelen;
}

static socklen_t from_from(int fd, struct sockaddr_un *sa)
{
    char b[8];
    socklen_t l = sizeof *sa;
    memset(sa, 0x55, sizeof *sa);
    if (recvfrom(fd, b, sizeof b, 0, (struct sockaddr *)sa, &l) < 0)
        return 9999;
    return l;
}

int main(void)
{
    struct sockaddr_un sa;
    int sv[2];
    check("socketpair stream", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    write(sv[1], "a", 1);
    check("stream pair: recvmsg namelen 0", from_msg(sv[0], &sa) == 0);
    write(sv[1], "a", 1);
    check("stream pair: recvfrom len 0", from_from(sv[0], &sa) == 0);
    close(sv[0]);
    close(sv[1]);
    check("socketpair dgram", socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0);
    write(sv[1], "a", 1);
    check("dgram pair: recvmsg namelen 0", from_msg(sv[0], &sa) == 0);
    close(sv[0]);
    close(sv[1]);

    /* a named listener: what the client reads comes from its name */
    char path[] = "/tmp/unixfromXXXXXX";
    close(mkstemp(path));
    unlink(path);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    struct stat st;
    check("fchmod of an unbound socket", fchmod(l, 0700) == 0);      /* (conmon: the name bind makes gets it) */
    check("bind", bind(l, (struct sockaddr *)&a, sizeof a) == 0 && listen(l, 1) == 0);
    check("its name: 0700", stat(path, &st) == 0 && (st.st_mode & 0777) == 0700);
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    check("connect", connect(c, (struct sockaddr *)&a, sizeof a) == 0);
    int s = accept(l, 0, 0);
    write(s, "a", 1);
    socklen_t n = from_msg(c, &sa);
    check("from the listener's name: length", n == 2 + strlen(path) + 1);
    check("from the listener's name: path", n < 9999 && sa.sun_family == AF_UNIX && strcmp(sa.sun_path, path) == 0);
    write(c, "a", 1);
    check("from an unnamed client: 0", from_msg(s, &sa) == 0);
    close(s);
    close(c);
    close(l);
    unlink(path);

    /* an unconnected datagram socket, from an unbound sender */
    int d = socket(AF_UNIX, SOCK_DGRAM, 0);
    check("dgram bind", bind(d, (struct sockaddr *)&a, sizeof a) == 0);
    int u = socket(AF_UNIX, SOCK_DGRAM, 0);
    check("sendto", sendto(u, "a", 1, 0, (struct sockaddr *)&a, sizeof a) == 1);
    check("dgram from unbound: 0", from_from(d, &sa) == 0);
    close(u);

    /* bound ones, by a path and by an abstract name: two messages waiting, each its own sender */
    struct sockaddr_un b = a, x = { .sun_family = AF_UNIX, .sun_path = "\0unixfrom" };
    strcat(b.sun_path, ".b");
    socklen_t xl = 2 + 9;
    int p = socket(AF_UNIX, SOCK_DGRAM, 0), q = socket(AF_UNIX, SOCK_DGRAM, 0);
    check("binds", bind(p, (struct sockaddr *)&b, sizeof b) == 0 && bind(q, (struct sockaddr *)&x, xl) == 0);
    check("sends", sendto(p, "p", 1, 0, (struct sockaddr *)&a, sizeof a) == 1 &&
                   sendto(q, "q", 1, 0, (struct sockaddr *)&a, sizeof a) == 1 &&
                   sendto(p, "p", 1, 0, (struct sockaddr *)&a, sizeof a) == 1);
    char c1;
    n = sizeof sa;
    check("peek: the path", recvfrom(d, &c1, 1, MSG_PEEK, (struct sockaddr *)&sa, &n) == 1 &&
                            n == 2 + strlen(b.sun_path) + 1 && !strcmp(sa.sun_path, b.sun_path));
    n = from_from(d, &sa);
    check("recvfrom: the path", n == 2 + strlen(b.sun_path) + 1 && !strcmp(sa.sun_path, b.sun_path));
    check("an answer to it", sendto(d, "r", 1, 0, (struct sockaddr *)&sa, n) == 1 && read(p, &c1, 1) == 1 && c1 == 'r');
    n = from_msg(d, &sa);
    check("recvmsg: the abstract name", n == xl && !memcmp(sa.sun_path, x.sun_path, 9));
    close(p);
    n = from_msg(d, &sa);
    check("a sender gone: its name", n == 2 + strlen(b.sun_path) + 1 && !strcmp(sa.sun_path, b.sun_path));
    close(q);
    unlink(b.sun_path);
    close(d);
    unlink(path);

    printf("unixfromtest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}

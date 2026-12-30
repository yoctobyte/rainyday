/* Rainyday: a UDP socket's connect to AF_UNSPEC: it has no peer any more,
   takes datagrams from anyone, keeps a port bind was asked for and gives
   back one it was not (as getaddrinfo uses it: address after address with
   one socket). IPv4, IPv6 and one after the other. "udpdisctest: ok". The
   same on Linux. */
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("udpdisctest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static struct sockaddr_storage at(int v6, int port)
{
    struct sockaddr_storage u;
    memset(&u, 0, sizeof u);
    if (v6)
        *(struct sockaddr_in6 *)&u = (struct sockaddr_in6){ .sin6_family = AF_INET6, .sin6_port = htons((unsigned short)port),
                                                            .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    else
        *(struct sockaddr_in *)&u = (struct sockaddr_in){ .sin_family = AF_INET, .sin_port = htons((unsigned short)port),
                                                          .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    return u;
}
static socklen_t size(int v6) { return v6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in); }

static int port(int s)
{
    struct sockaddr_storage u;
    socklen_t n = sizeof u;
    if (getsockname(s, (void *)&u, &n))
        return -1;
    return ntohs(u.ss_family == AF_INET6 ? ((struct sockaddr_in6 *)&u)->sin6_port : ((struct sockaddr_in *)&u)->sin_port);
}

static int off(int s)
{
    struct sockaddr_storage u;
    memset(&u, 0, sizeof u);
    return connect(s, (void *)&u, sizeof(struct sockaddr));
}

static void run(int v6)
{
    int v = v6 ? 6 : 4, fam = v6 ? AF_INET6 : AF_INET;
    int s = socket(fam, SOCK_DGRAM, 0), o = socket(fam, SOCK_DGRAM, 0);
    struct sockaddr_storage a = at(v6, 7611), b = at(v6, 7612), c = at(v6, 7613), u;
    socklen_t n = sizeof u;
    char x[8];
    CHECK(!bind(s, (void *)&a, size(v6)) && !bind(o, (void *)&b, size(v6)), "IPv%d: bind", v);
    CHECK(!off(s), "IPv%d: of one not connected", v);
    CHECK(!connect(s, (void *)&c, size(v6)), "IPv%d: connect", v);
    CHECK(sendto(o, "1", 1, 0, (void *)&a, size(v6)) == 1 || errno == ECONNREFUSED, "IPv%d: send", v);
    errno = 0;
    CHECK(recv(s, x, 8, MSG_DONTWAIT) < 0 && errno == EAGAIN, "IPv%d: another's datagram on a connected one", v);
    recv(o, x, 8, MSG_DONTWAIT);        /* (port unreachable's error taken) */
    CHECK(!off(s), "IPv%d: disconnect", v);
    errno = 0;
    CHECK(getpeername(s, (void *)&u, &n) < 0 && errno == ENOTCONN, "IPv%d: getpeername after", v);
    errno = 0;
    CHECK(send(s, "2", 1, 0) < 0 && errno == EDESTADDRREQ, "IPv%d: send after", v);
    CHECK(port(s) == 7611, "IPv%d: its port is %d", v, port(s));
    CHECK(sendto(o, "3", 1, 0, (void *)&a, size(v6)) == 1 && recv(s, x, 8, MSG_DONTWAIT) == 1 && x[0] == '3',
          "IPv%d: anyone's datagram after", v);
    CHECK(!connect(s, (void *)&b, size(v6)) && send(s, "4", 1, 0) == 1 && recv(o, x, 8, MSG_DONTWAIT) == 1 && x[0] == '4',
          "IPv%d: connected anew", v);
    close(s);
    s = socket(fam, SOCK_DGRAM, 0);     /* a port it was not asked for: gone */
    CHECK(!connect(s, (void *)&b, size(v6)) && port(s) > 0, "IPv%d: a port by connect", v);
    CHECK(!off(s) && port(s) == 0, "IPv%d: that port after: %d", v, port(s));
    CHECK(!connect(s, (void *)&b, size(v6)) && port(s) > 0, "IPv%d: and one again", v);
    close(s), close(o);
}

int main(void)
{
    struct ifreq r = { .ifr_name = "lo" };      /* (a bare guest's is down) */
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (!ioctl(s, SIOCGIFFLAGS, &r) && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
    run(0);
    run(1);
    /* an IPv6 socket: to an IPv6 address, then to an IPv4 one (getaddrinfo) */
    s = socket(AF_INET6, SOCK_DGRAM, 0);
    struct sockaddr_storage a = at(1, 9), u;
    struct sockaddr_in6 m = { .sin6_family = AF_INET6, .sin6_port = htons(9) };
    m.sin6_addr.s6_addr[10] = m.sin6_addr.s6_addr[11] = 0xFF, m.sin6_addr.s6_addr[12] = 127, m.sin6_addr.s6_addr[15] = 1;
    socklen_t n = sizeof u;
    CHECK(!connect(s, (void *)&a, sizeof m) && !off(s) && !connect(s, (void *)&m, sizeof m), "IPv6, then IPv4");
    CHECK(!getsockname(s, (void *)&u, &n) && !memcmp(&((struct sockaddr_in6 *)&u)->sin6_addr, &m.sin6_addr, 16),
          "the source address towards an IPv4 one");
    CHECK(!off(s) && !connect(s, (void *)&a, sizeof m), "and IPv6 again");
    errno = 0;
    CHECK(connect(s, (void *)&a, 1) < 0 && errno == EINVAL, "one byte of address");
    close(s);
    if (!bad)
        printf("udpdisctest: ok\n");
    return bad;
}

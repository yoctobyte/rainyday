/* Rainyday: UDP to ourselves, IPv4 and IPv6: what a CPU second moves, for a
   few sizes, one process sending and reading by turns; every byte looked at
   now and then, many datagrams waiting at once, and one to two readers (a
   multicast group). "udpspeedtest: ok"; the speeds only told. The same on
   Linux. */
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;
static unsigned char out[65536], in[65536];
#define FAIL(...) do { int e_ = errno; printf("udpspeedtest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } while (0)

static double cpu(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
    return (double)(r.ru_utime.tv_sec + r.ru_stime.tv_sec) + (double)(r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e6;
}

static void fill(unsigned seed, size_t n)
{
    for (size_t i = 0; i < n; i++)
        out[i] = (unsigned char)(i * 7 + (i >> 8) + seed);
}

/* a socket connected to itself: what it sends it gets */
static int self(int v6)
{
    struct sockaddr_in6 a6 = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    struct sockaddr_in a4 = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    struct sockaddr *a = v6 ? (void *)&a6 : (void *)&a4;
    socklen_t k = v6 ? sizeof a6 : sizeof a4;
    int s = socket(a->sa_family, SOCK_DGRAM, 0);
    if (s < 0 || bind(s, a, k) || getsockname(s, a, &k) || connect(s, a, k))
        FAIL("IPv%d: a socket", v6 ? 6 : 4);
    return s;
}

static void speed(int v6, size_t size)
{
    int s = self(v6);
    double t0 = cpu(), t;
    unsigned long long n = 0;
    do {
        for (int i = 0; i < 64; i++, n++)
            if (send(s, out, size, 0) != (ssize_t)size || recv(s, in, sizeof in, MSG_DONTWAIT) != (ssize_t)size) {
                FAIL("IPv%d, %zu bytes", v6 ? 6 : 4, size);
                close(s);
                return;
            }
    } while ((t = cpu() - t0) < 0.3);
    printf("udpspeedtest: (IPv%d, datagrams of %zu: %.0f MiB a CPU second)\n", v6 ? 6 : 4, size,
           (double)n * (double)size / 1048576 / t);
    close(s);
}

/* sizes about a page, an Ethernet frame and the largest; several waiting */
static void whole(int v6)
{
    static const size_t sizes[] = { 1, 1452, 1453, 1472, 1473, 1500, 4096, 9000, 32768, 65000, 65507, 65527 };
    int s = self(v6);
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes - !v6; i++) {     /* (the last: IPv6's most) */
        for (unsigned k = 0; k < 2; k++) {
            fill(i + k, sizes[i]);
            if (send(s, out, sizes[i], 0) != (ssize_t)sizes[i])
                FAIL("IPv%d: send of %zu", v6 ? 6 : 4, sizes[i]);
        }
        for (unsigned k = 0; k < 2; k++) {
            fill(i + k, sizes[i]);
            ssize_t n = recv(s, in, sizeof in, MSG_DONTWAIT);
            if (n != (ssize_t)sizes[i] || memcmp(in, out, sizes[i]))
                FAIL("IPv%d: %zu bytes came as %zd, or as others", v6 ? 6 : 4, sizes[i], n);
        }
    }
    errno = 0;
    if (send(s, out, 65508 + (v6 ? 20 : 0), 0) != -1 || errno != EMSGSIZE)
        FAIL("IPv%d: more than a datagram holds", v6 ? 6 : 4);
    close(s);
}

static void group(void)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7707), .sin_addr.s_addr = inet_addr("239.7.7.8") };
    struct ip_mreq m = { .imr_multiaddr = a.sin_addr, .imr_interface.s_addr = htonl(INADDR_LOOPBACK) };
    int r[2], one = 1;
    for (int i = 0; i < 2; i++) {
        r[i] = socket(AF_INET, SOCK_DGRAM, 0);
        if (setsockopt(r[i], SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) || bind(r[i], (void *)&a, sizeof a) ||
            setsockopt(r[i], IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m))
            FAIL("a group's reader");
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &m.imr_interface, 4);
    fill(99, 20000);
    if (sendto(s, out, 20000, 0, (void *)&a, sizeof a) != 20000)
        FAIL("to a group");
    for (int i = 0; i < 2; i++) {
        ssize_t n = recv(r[i], in, sizeof in, MSG_DONTWAIT);
        if (n != 20000 || memcmp(in, out, 20000))
            FAIL("a group's reader %d got %zd", i, n);
        close(r[i]);
    }
    close(s);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    struct ifreq r = { .ifr_name = "lo" };      /* (a bare guest's is down) */
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (!ioctl(s, SIOCGIFFLAGS, &r) && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
    for (int v6 = 0; v6 < 2; v6++) {
        whole(v6);
        speed(v6, 100);
        speed(v6, 1400);
        speed(v6, 8000);
        speed(v6, 60000);
    }
    group();
    if (!bad)
        printf("udpspeedtest: ok\n");
    return bad;
}

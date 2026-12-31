/* Rainyday: /proc/net/tcp and tcp6 list the connections no program has
   too (ticket 0164): not accepted yet, or closed by their program and
   finishing, inode 0 as on Linux; the queues' bytes, the maker's uid; one
   that is over is not listed. Prints "proctcptest: ok". */
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ::ffff:127.0.0.1: each 32-bit word printed as the CPU reads it, on Linux too */
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define V4MAPPED_LO "00000000000000000000FFFF7F000001"
#else
#define V4MAPPED_LO "0000000000000000FFFF00000100007F"
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("proctcptest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

struct line { char lip[33], rip[33]; unsigned st, tx, rx, uid; unsigned long ino; };

/* the line with these ports (state st, or any: 0): 1, or 0: none */
static int find(int six, unsigned lport, unsigned rport, unsigned st, struct line *l)
{
    FILE *f = fopen(six ? "/proc/net/tcp6" : "/proc/net/tcp", "r");
    char s[400];
    int got = 0;
    while (f && !got && fgets(s, sizeof s, f)) {
        unsigned lp, rp;
        if (sscanf(s, " %*d: %32[0-9A-F]:%X %32[0-9A-F]:%X %X %X:%X %*X:%*X %*X %u %*d %lu", l->lip, &lp, l->rip, &rp,
                   &l->st, &l->tx, &l->rx, &l->uid, &l->ino) == 9)
            got = lp == lport && rp == rport && (!st || l->st == st);
    }
    if (f)
        fclose(f);
    return got;
}

/* the same, waited for up to 3 s */
static int comes(int six, unsigned lport, unsigned rport, unsigned st, struct line *l)
{
    for (int i = 0; i < 60; i++) {
        if (find(six, lport, rport, st, l))
            return 1;
        usleep(50000);
    }
    return 0;
}

static unsigned long ino(int fd)
{
    struct stat st;
    return fstat(fd, &st) ? 0 : (unsigned long)st.st_ino;
}

static int listener(int port)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    return bind(l, (struct sockaddr *)&at, sizeof at) || listen(l, 4) ? -1 : l;
}

static int client(int port, unsigned *own)
{
    int c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof at;
    int r = connect(c, (struct sockaddr *)&at, sizeof at);
    getsockname(c, (struct sockaddr *)&at, &n);
    *own = ntohs(at.sin_port);
    return r ? -1 : c;
}

int main(void)
{
    struct ifreq ifr = { .ifr_name = "lo" };
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    ioctl(u, SIOCGIFFLAGS, &ifr);
    ifr.ifr_flags |= IFF_UP;
    ioctl(u, SIOCSIFFLAGS, &ifr);
    struct line a;
    unsigned p;

    int l = listener(7360);
    check("a listener", l >= 0 && find(0, 7360, 0, 0, &a) && a.st == 10 && a.ino == ino(l) && a.rx == 0);
    int c = client(7360, &p);
    check("connected", c >= 0 && find(0, p, 7360, 0, &a) && a.st == 1 && a.ino == ino(c));
    check("its other end, not accepted yet: inode 0", comes(0, 7360, p, 1, &a) && a.ino == 0 && !strcmp(a.lip, a.rip));
    check("the listener's queue: 1", find(0, 7360, 0, 10, &a) && a.rx == 1);
    int s = accept(l, 0, 0);
    check("accepted: its inode", s >= 0 && find(0, 7360, p, 1, &a) && a.ino == ino(s) && a.ino);
    check("the queue is empty", find(0, 7360, 0, 10, &a) && a.rx == 0);
    check("5 bytes", write(c, "hello", 5) == 5);
    usleep(100000);
    check("not read yet: rx_queue 5", find(0, 7360, p, 1, &a) && a.rx == 5);
    char b[8];
    check("read: 0", read(s, b, 8) == 5 && find(0, 7360, p, 1, &a) && a.rx == 0);
    close(c);
    check("closed, the other end open: FIN_WAIT2, inode 0", comes(0, p, 7360, 5, &a) && a.ino == 0);
    check("the other end: CLOSE_WAIT, its inode", find(0, 7360, p, 8, &a) && a.ino == ino(s));
    close(s);
    check("both closed: TIME_WAIT, inode 0", comes(0, p, 7360, 6, &a) && a.ino == 0 && a.uid == 0);
    check("the other end is gone", !find(0, 7360, p, 0, &a));

    /* reset: the one still held is over, and not listed */
    c = client(7360, &p);
    s = accept(l, 0, 0);
    struct linger lg = { 1, 0 };
    setsockopt(s, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
    close(s);
    usleep(100000);
    check("reset: neither end is listed", c >= 0 && !find(0, p, 7360, 0, &a) && !find(0, 7360, p, 0, &a));
    close(c);
    close(l);
    check("the listener closed: gone", !find(0, 7360, 0, 0, &a));

    /* an IPv6 listener's connection from IPv4: in tcp6, the client in tcp */
    l = socket(AF_INET6, SOCK_STREAM, 0);
    int no = 0;
    struct sockaddr_in6 at6 = { .sin6_family = AF_INET6, .sin6_port = htons(7361) };
    setsockopt(l, IPPROTO_IPV6, IPV6_V6ONLY, &no, sizeof no);
    check("a listener on ::", bind(l, (struct sockaddr *)&at6, sizeof at6) == 0 && listen(l, 4) == 0 &&
          find(1, 7361, 0, 10, &a) && a.ino == ino(l) && !find(0, 7361, 0, 0, &a));
    c = client(7361, &p);
    check("IPv4 to it, not accepted: in tcp6 as ::ffff:127.0.0.1, inode 0", c >= 0 && comes(1, 7361, p, 1, &a) &&
          a.ino == 0 && !strcmp(a.lip, V4MAPPED_LO) && !strcmp(a.rip, a.lip) && !find(0, 7361, p, 0, &a));
    check("the client in tcp alone", find(0, p, 7361, 1, &a) && a.ino == ino(c) && !find(1, p, 7361, 0, &a));
    s = accept(l, 0, 0);
    close(s);
    check("closed: still in tcp6", comes(1, 7361, p, 5, &a) && a.ino == 0 && !find(0, 7361, p, 0, &a));
    close(c);
    close(l);

    int kid = fork();
    if (kid == 0) {
        if (setgid(1234) || setuid(1234) || (l = listener(7362)) < 0)
            _exit(1);
        _exit(!(find(0, 7362, 0, 10, &a) && a.uid == 1234 && a.ino == ino(l)));
    }
    int st;
    check("the maker's uid", waitpid(kid, &st, 0) == kid && st == 0);
    puts(bad ? "proctcptest: FAILED" : "proctcptest: ok");
    return bad;
}

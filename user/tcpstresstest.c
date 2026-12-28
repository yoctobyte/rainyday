/* tcpstresstest: TCP through a lossy wire, many connections at once, a
   minute (DURATION seconds; with several CPUs: QEMU_EXTRA="-smp 4").
   Two network namespaces, each with a TUN (10.88.0.1 and 10.88.0.2); the
   parent holds both and is the wire between them: it drops 3% of the
   packets, sends 1% twice and holds 2% back behind the next ones
   (reordered). In one namespace a server answers each connection on its
   own thread; in the other, 8 client threads connect, send 256 KiB to
   1 MiB of a pattern their own, half-close, and read back the count and a
   sum of what arrived; over and over. Every byte as sent, in order, every
   connection to its end (none stuck 30 s), both namespaces' TCP still
   whole at the end. "tcpstresstest: ok". Not in the default list (a
   minute or more): tools/units.sh KERNEL tcpstresstest. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define IFF_TUN_   0x0001
#define IFF_NO_PI_ 0x1000
#define TUNSETIFF_ _IOW('T', 202, int)
#define SRV  0x0a580001u                /* 10.88.0.1 */
#define CLI  0x0a580002u                /* 10.88.0.2 */
#define PORT 5000
#define THREADS 8

static int fails;

static void check(const char *what, int ok)
{
    printf("tcpstresstest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
}

static int if_up(const char *name, uint32_t addr, uint32_t mask)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strncpy(r.ifr_name, name, IFNAMSIZ - 1);
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    a->sin_family = AF_INET;
    if (addr) {
        a->sin_addr.s_addr = htonl(addr);
        if (ioctl(s, SIOCSIFADDR, &r) < 0)
            return -1;
        a->sin_addr.s_addr = htonl(mask);
        if (ioctl(s, SIOCSIFNETMASK, &r) < 0)
            return -1;
    }
    if (ioctl(s, SIOCGIFFLAGS, &r) < 0)
        return -1;
    r.ifr_flags |= IFF_UP;
    if (ioctl(s, SIOCSIFFLAGS, &r) < 0)
        return -1;
    close(s);
    return 0;
}

static int tun_make(const char *name)
{
    int fd = open("/dev/net/tun", O_RDWR);
    if (fd < 0)
        return -1;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, name);
    r.ifr_flags = (short)(IFF_TUN_ | IFF_NO_PI_);
    if (ioctl(fd, TUNSETIFF_, &r) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void send_fd(int sock, int fd)
{
    char c = 0;
    struct iovec io = { &c, 1 };
    char cb[CMSG_SPACE(sizeof(int))];
    struct msghdr m = { 0 };
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = cb;
    m.msg_controllen = sizeof cb;
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &fd, sizeof fd);
    sendmsg(sock, &m, 0);
}

static int recv_fd(int sock)
{
    char c;
    struct iovec io = { &c, 1 };
    char cb[CMSG_SPACE(sizeof(int))];
    struct msghdr m = { 0 };
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = cb;
    m.msg_controllen = sizeof cb;
    if (recvmsg(sock, &m, 0) <= 0)
        return -1;
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    int fd = -1;
    if (h && h->cmsg_type == SCM_RIGHTS)
        memcpy(&fd, CMSG_DATA(h), sizeof fd);
    return fd;
}

/* the pattern of connection id: byte i */
static uint8_t pat(uint32_t id, uint64_t i)
{
    return (uint8_t)(id * 131 + i * 7 + (i >> 9) * 13);
}

static void timeouts(int fd)
{
    struct timeval tv = { 30, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

/* ---- the server's namespace: each connection on a thread of its own ---- */

static void *serve(void *arg)
{
    int fd = (int)(intptr_t)arg;
    timeouts(fd);
    uint8_t b[16384];
    uint32_t id = 0;
    uint64_t got = 0, bad = 0;
    ssize_t n;
    int have_id = 0;
    while ((n = read(fd, b, sizeof b)) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (!have_id) {             /* (the first 4 bytes: whose it is) */
                id = id >> 8 | (uint32_t)b[i] << 24;
                if (++got == 4)
                    have_id = 1;
                continue;
            }
            bad += b[i] != pat(id, got - 4);
            got++;
        }
    }
    uint64_t reply[2] = { got, bad | (n < 0 ? 1ull << 63 : 0) };
    if (write(fd, reply, sizeof reply) != sizeof reply)
        bad++;
    close(fd);
    return 0;
}

static int listener(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(SRV) };
    if (bind(l, (struct sockaddr *)&a, sizeof a) < 0 || listen(l, 64) < 0)
        _exit(2);
    return l;
}

static void server(int l)
{
    for (;;) {
        int c = accept(l, 0, 0);
        if (c < 0)
            continue;
        pthread_t t;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&at, 128 * 1024);
        if (pthread_create(&t, &at, serve, (void *)(intptr_t)c) != 0)
            close(c);
    }
}

/* ---- the clients' namespace ---- */

static time_t end;
static uint64_t total[THREADS], conns[THREADS], errs[THREADS];

static void *client(void *arg)
{
    int k = (int)(intptr_t)arg;
    uint64_t rs = 0x9e3779b97f4a7c15ull * (uint64_t)(k + 1);
    uint8_t b[16384];
    for (uint32_t round = 0; time(0) < end; round++) {
        rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17;
        uint32_t id = (uint32_t)(k << 24 | round);
        uint64_t len = 256 * 1024 + rs % (768 * 1024);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        timeouts(fd);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(SRV) };
        if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
            printf("tcpstresstest: (thread %d: connect: %s)\n", k, strerror(errno));
            errs[k]++;
            close(fd);
            continue;
        }
        int ok = write(fd, &id, 4) == 4;
        for (uint64_t at = 0; ok && at < len;) {
            size_t n = len - at < sizeof b ? (size_t)(len - at) : sizeof b;
            for (size_t i = 0; i < n; i++)
                b[i] = pat(id, at + i);
            ssize_t w = write(fd, b, n);
            if (w <= 0) {
                printf("tcpstresstest: (thread %d, connection %u: write at %llu: %s)\n", k, round,
                       (unsigned long long)at, w < 0 ? strerror(errno) : "0");
                ok = 0;
                break;
            }
            at += (uint64_t)w;
        }
        shutdown(fd, SHUT_WR);
        uint64_t reply[2] = { 0, 0 };
        size_t have = 0;
        while (ok && have < sizeof reply) {
            ssize_t r = read(fd, (char *)reply + have, sizeof reply - have);
            if (r <= 0) {
                printf("tcpstresstest: (thread %d, connection %u: the reply: %s)\n", k, round,
                       r < 0 ? strerror(errno) : "closed");
                ok = 0;
                break;
            }
            have += (size_t)r;
        }
        if (ok && (reply[0] != len + 4 || reply[1] != 0)) {
            printf("tcpstresstest: (thread %d, connection %u: the server got %llu of %llu bytes, %llu wrong%s)\n", k,
                   round, (unsigned long long)reply[0], (unsigned long long)len + 4,
                   (unsigned long long)(reply[1] & ~(1ull << 63)), reply[1] >> 63 ? ", a read failed" : "");
            ok = 0;
        }
        close(fd);
        if (ok) {
            conns[k]++;
            total[k] += len;
        } else
            errs[k]++;
    }
    return 0;
}

/* one namespace: a TUN in it, up, its fd to the parent */
static pid_t side(int sock, const char *name, uint32_t addr, int role)
{
    pid_t p = fork();
    if (p)
        return p;
    if (unshare(CLONE_NEWNET) < 0)
        _exit(3);
    if_up("lo", 0x7f000001u, 0xff000000u);
    int t = tun_make(name);
    if (t < 0 || if_up(name, addr, 0xffffff00u) < 0)
        _exit(4);
    int l = role == 0 ? listener() : -1;       /* (before the parent hears of us: no client comes too early) */
    send_fd(sock, t);
    close(t);
    if (role == 0)
        server(l);
    char c;
    if (read(sock, &c, 1) != 1)         /* (the parent says go once both are up) */
        _exit(5);
    pthread_t th[THREADS];
    for (int k = 0; k < THREADS; k++)
        pthread_create(&th[k], 0, client, (void *)(intptr_t)k);
    uint64_t all = 0, n = 0, e = 0;
    for (int k = 0; k < THREADS; k++) {
        pthread_join(th[k], 0);
        all += total[k], n += conns[k], e += errs[k];
    }
    printf("tcpstresstest: (%llu connections, %llu MiB moved, %llu failed)\n", (unsigned long long)n,
           (unsigned long long)(all >> 20), (unsigned long long)e);
    _exit(e || n < THREADS ? 1 : 0);
}

/* the machine's time so far, in seconds: busy, idle, taken by a virtual machine's host */
static void cpu_time(double v[3])
{
    unsigned long long x[8] = { 0 };
    FILE *f = fopen("/proc/stat", "r");
    if (f && fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", x, x + 1, x + 2, x + 3, x + 4, x + 5, x + 6, x + 7) != 8)
        x[0] = 0;
    if (f)
        fclose(f);
    double hz = (double)sysconf(_SC_CLK_TCK);
    v[0] = (double)(x[0] + x[1] + x[2] + x[5] + x[6]) / hz, v[1] = (double)(x[3] + x[4]) / hz, v[2] = (double)x[7] / hz;
}

int main(void)
{
    double c0[3], c1[3];
    cpu_time(c0);
    setvbuf(stdout, 0, _IONBF, 0);
    int seconds = getenv("DURATION") ? atoi(getenv("DURATION")) : 60;
    int ss[2], cs[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, ss);
    socketpair(AF_UNIX, SOCK_STREAM, 0, cs);
    end = time(0) + seconds + 2;
    pid_t srv = side(ss[1], "tsa", SRV, 0), cli = side(cs[1], "tsb", CLI, 1);
    int ta = recv_fd(ss[0]), tb = recv_fd(cs[0]);
    check("two namespaces, a TUN in each", ta >= 0 && tb >= 0);
    if (ta < 0 || tb < 0)
        return 1;
    end = time(0) + seconds;
    if (write(cs[0], "g", 1) != 1)
        return 1;
    /* the wire: lossy, both ways */
    uint64_t rs = 12345, moved = 0, dropped = 0, twice = 0, late = 0;
    static uint8_t held[2][2048];
    size_t heldn[2] = { 0, 0 };
    int heldk[2] = { 0, 0 };
    int st = 0, done = 0;
    while (!done) {
        struct pollfd p[2] = { { ta, POLLIN, 0 }, { tb, POLLIN, 0 } };
        poll(p, 2, 100);
        for (int s = 0; s < 2; s++) {
            if (!(p[s].revents & POLLIN))
                continue;
            uint8_t b[2048];
            ssize_t n = read(p[s].fd, b, sizeof b);
            if (n <= 0)
                continue;
            int to = s ? ta : tb;
            rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17;
            unsigned r = (unsigned)(rs % 100);
            if (r < 3) {
                dropped++;
                continue;
            }
            if (r < 5 && !heldn[s]) {   /* (held behind the next two) */
                memcpy(held[s], b, (size_t)n);
                heldn[s] = (size_t)n;
                heldk[s] = 2;
                late++;
                continue;
            }
            if (write(to, b, (size_t)n) == n)
                moved++;
            if (r < 6) {
                twice++;
                if (write(to, b, (size_t)n) < 0)
                    twice--;
            }
            if (heldn[s] && --heldk[s] <= 0) {
                if (write(to, held[s], heldn[s]) < 0)
                    dropped++;
                heldn[s] = 0;
            }
        }
        for (int s = 0; s < 2; s++)     /* (nothing behind it: let it go after a while) */
            if (heldn[s] && !(p[s].revents & POLLIN)) {
                if (write(s ? ta : tb, held[s], heldn[s]) < 0)
                    dropped++;
                heldn[s] = 0;
            }
        if (waitpid(cli, &st, WNOHANG) == cli)
            done = 1;
        if (time(0) > end + 120) {      /* (the clients stuck) */
            kill(cli, SIGKILL);
            waitpid(cli, &st, 0);
            printf("tcpstresstest: (the clients did not finish: killed)\n");
            st = 1 << 8;
            done = 1;
        }
    }
    cpu_time(c1);
    printf("tcpstresstest: (CPU seconds: %.1f busy, %.1f idle, %.1f taken by the host)\n", c1[0] - c0[0], c1[1] - c0[1],
           c1[2] - c0[2]);
    printf("tcpstresstest: (the wire: %llu packets passed, %llu dropped, %llu twice, %llu late)\n",
           (unsigned long long)moved, (unsigned long long)dropped, (unsigned long long)twice,
           (unsigned long long)late);
    check("every connection to its end, every byte as sent, in order", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("the wire lost, doubled and reordered packets", dropped > 100 && twice > 10 && late > 10);
    kill(srv, SIGKILL);
    waitpid(srv, 0, 0);
    printf("tcpstresstest: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}

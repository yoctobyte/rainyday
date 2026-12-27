/* sockstresstest: unix and UDP sockets from many threads at once, a
   minute (meant for several CPUs, and BIGLOCK=n). Each of 12 threads, over
   and over: a unix stream pair, a seqpacket pair and a datagram pair, a
   writer thread and itself reading; messages of random sizes, each one's
   bytes its own (sequence number and length inside), file descriptors
   passed along with some (SCM_RIGHTS: a pipe whose far end tells what it
   is), one side closed early now and then (the other must see the end,
   not hang or crash). UDP: 4 senders to 4 receivers on 127.0.0.1, each
   datagram checked whole (loss is allowed, a wrong byte is not). Then no
   file descriptor left over. "sockstresstest: ok". Not in the default
   list: tools/units.sh KERNEL sockstresstest. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define UNIX_THREADS 12
#define UDP_PAIRS 4

static time_t end;
static volatile int bad;
static pthread_mutex_t out = PTHREAD_MUTEX_INITIALIZER;

static void complain(const char *fmt, unsigned long a, unsigned long b, unsigned long c)
{
    pthread_mutex_lock(&out);
    if (bad < 20) {
        printf("sockstresstest: (");
        printf(fmt, a, b, c);
        printf(")\n");
    }
    bad++;
    pthread_mutex_unlock(&out);
}

static uint64_t rnd(uint64_t *s)
{
    *s ^= *s << 13, *s ^= *s >> 7, *s ^= *s << 17;
    return *s;
}

static uint8_t pat(uint32_t seq, uint32_t i)
{
    return (uint8_t)(seq * 29 + i * 11 + (i >> 8));
}

/* a message: [seq][len][bytes...] */
static size_t make(uint8_t *b, uint32_t seq, uint32_t len)
{
    memcpy(b, &seq, 4);
    memcpy(b + 4, &len, 4);
    for (uint32_t i = 0; i < len; i++)
        b[8 + i] = pat(seq, i);
    return 8 + len;
}

static int good(const uint8_t *b, size_t n, uint32_t *seq)
{
    uint32_t len;
    if (n < 8)
        return 0;
    memcpy(seq, b, 4);
    memcpy(&len, b + 4, 4);
    if (8 + (size_t)len != n)
        return 0;
    for (uint32_t i = 0; i < len; i++)
        if (b[8 + i] != pat(*seq, i))
            return 0;
    return 1;
}

static int send_with_fd(int s, const uint8_t *b, size_t n, int fd)
{
    struct iovec io = { (void *)b, n };
    char cb[CMSG_SPACE(sizeof(int))];
    struct msghdr m = { 0 };
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    if (fd >= 0) {
        m.msg_control = cb;
        m.msg_controllen = sizeof cb;
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_RIGHTS;
        h->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h), &fd, sizeof fd);
    }
    return (int)sendmsg(s, &m, MSG_NOSIGNAL);
}

struct job { int s, type, early; uint32_t count; uint64_t seed; };

/* the writer: count messages (an fd with every 7th), then closes */
static void *writer(void *arg)
{
    struct job *j = arg;
    static __thread uint8_t b[70000];
    for (uint32_t seq = 0; seq < j->count; seq++) {
        uint32_t max = j->type == SOCK_DGRAM ? 4000 : 60000;
        uint32_t len = (uint32_t)(rnd(&j->seed) % max);
        size_t n = make(b, seq, len);
        int p[2] = { -1, -1 };
        if (seq % 7 == 3 && pipe(p) == 0) {
            if (write(p[1], &seq, 4) != 4)
                complain("a pipe write failed", 0, 0, 0);
            close(p[1]);
        }
        int r;
        if (j->type == SOCK_STREAM) {   /* (the fd with the first piece) */
            size_t at = 0;
            r = 0;
            while (at < n) {
                int w = at == 0 ? send_with_fd(j->s, b, n, p[0]) : (int)send(j->s, b + at, n - at, MSG_NOSIGNAL);
                if (w <= 0) {
                    r = -1;
                    break;
                }
                at += (size_t)w;
            }
        } else
            r = send_with_fd(j->s, b, n, p[0]);
        if (p[0] >= 0)
            close(p[0]);
        if (r < 0) {
            if (!j->early || (errno != EPIPE && errno != ECONNRESET && errno != ECONNREFUSED))
                complain("send %lu: errno %lu (type %lu)", seq, (unsigned long)errno, (unsigned long)j->type);
            break;
        }
    }
    close(j->s);
    return 0;
}

static ssize_t recv_fd(int s, uint8_t *b, size_t n, int *fd)
{
    struct iovec io = { b, n };
    char cb[CMSG_SPACE(4 * sizeof(int))];
    struct msghdr m = { 0 };
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = cb;
    m.msg_controllen = sizeof cb;
    ssize_t r = recvmsg(s, &m, MSG_CMSG_CLOEXEC);
    *fd = -1;
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); r >= 0 && h; h = CMSG_NXTHDR(&m, h))
        if (h->cmsg_type == SCM_RIGHTS) {
            int k = (int)((h->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < k; i++) {
                int f;
                memcpy(&f, CMSG_DATA(h) + i * sizeof(int), sizeof f);
                if (*fd < 0)
                    *fd = f;
                else
                    close(f);           /* (more than one: not ours, but no leak) */
            }
        }
    if (m.msg_flags & MSG_CTRUNC)
        complain("control data cut short", 0, 0, 0);
    return r;
}

static void check_fd(int fd, uint32_t seq)
{
    if (fd < 0)
        return;
    uint32_t v = 0xffffffff;
    if (read(fd, &v, 4) != 4 || v != seq)
        complain("the fd passed with message %lu said %lu", seq, v, 0);
    close(fd);
}

static void *unix_worker(void *arg)
{
    int k = (int)(intptr_t)arg;
    uint64_t seed = 0x51ed2701u * (uint64_t)(k + 3);
    static __thread uint8_t b[140000];
    static const int types[3] = { SOCK_STREAM, SOCK_SEQPACKET, SOCK_DGRAM };
    while (time(0) < end) {
        int type = types[rnd(&seed) % 3];
        int sv[2];
        if (socketpair(AF_UNIX, type, 0, sv) < 0) {
            complain("socketpair: errno %lu", (unsigned long)errno, 0, 0);
            continue;
        }
        struct timeval tv = { 20, 0 };
        setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(sv[1], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        struct job j = { sv[1], type, 0, 20 + (uint32_t)(rnd(&seed) % 200), rnd(&seed) };
        uint32_t stop_at = rnd(&seed) % 5 == 0 ? (uint32_t)(rnd(&seed) % j.count) : UINT32_MAX;
        j.early = stop_at != UINT32_MAX;
        pthread_t w;
        pthread_create(&w, 0, writer, &j);
        uint32_t want = 0;
        if (type == SOCK_STREAM) {
            size_t have = 0;
            for (;;) {
                if (want == stop_at)
                    break;
                int f;
                ssize_t r = recv_fd(sv[0], b + have, sizeof b - have, &f);
                if (f >= 0) {           /* (a stream's fd: with some byte of a message; only readable) */
                    uint32_t v;
                    if (read(f, &v, 4) != 4)
                        complain("a stream's passed fd unreadable", 0, 0, 0);
                    close(f);
                }
                if (r <= 0) {
                    if (r < 0)
                        complain("stream read: errno %lu at message %lu", (unsigned long)errno, want, 0);
                    break;
                }
                have += (size_t)r;
                while (have >= 8) {
                    uint32_t len, seq;
                    memcpy(&len, b + 4, 4);
                    if (have < 8 + (size_t)len)
                        break;
                    if (!good(b, 8 + len, &seq) || seq != want)
                        complain("stream: message %lu wrong (got %lu, len %lu)", want, seq, len);
                    want++;
                    memmove(b, b + 8 + len, have - 8 - len);
                    have -= 8 + len;
                }
            }
            if (stop_at == UINT32_MAX && (want != j.count || have))
                complain("stream: %lu of %lu messages (%lu bytes over)", want, j.count, have);
        } else {
            for (;;) {
                if (want == stop_at)
                    break;
                int fd;
                ssize_t r = recv_fd(sv[0], b, sizeof b, &fd);
                if (r < 0) {
                    complain("read (type %lu): errno %lu at %lu", (unsigned long)type, (unsigned long)errno, want);
                    break;
                }
                if (r == 0 && type == SOCK_SEQPACKET)
                    break;              /* (the end) */
                uint32_t seq;
                if (!good(b, (size_t)r, &seq) || seq != want)
                    complain("type %lu: message %lu wrong (got %lu)", (unsigned long)type, want, seq);
                check_fd(fd, seq);
                if (++want == j.count && type == SOCK_DGRAM)
                    break;              /* (a datagram pair has no end to see) */
            }
            if (stop_at == UINT32_MAX && want != j.count)
                complain("type %lu: %lu of %lu messages", (unsigned long)type, want, j.count);
        }
        close(sv[0]);                   /* (early: the writer must see EPIPE, not hang) */
        pthread_join(w, 0);
    }
    return 0;
}

static uint64_t udp_got[UDP_PAIRS], udp_sent[UDP_PAIRS];

static int udp_sock[UDP_PAIRS];

static void *udp_recv(void *arg)
{
    int i = (int)(intptr_t)arg, s = udp_sock[i];
    int k = 0;
    uint8_t b[9000];
    for (;;) {
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, 2000) <= 0) {
            if (time(0) > end + 2)
                break;
            continue;
        }
        ssize_t r = recv(s, b, sizeof b, 0);
        if (r < 0)
            continue;
        uint32_t seq;
        if (!good(b, (size_t)r, &seq))
            complain("udp: a datagram wrong (%lu bytes)", (unsigned long)r, 0, 0);
        k++;
    }
    udp_got[i] = (uint64_t)k;
    close(s);
    return 0;
}

static void *udp_send(void *arg)
{
    int i = (int)(intptr_t)arg;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    uint64_t seed = 77 + (uint64_t)i;
    uint8_t b[9000];
    for (uint32_t seq = 0; time(0) < end; seq++) {
        int to = (int)(rnd(&seed) % UDP_PAIRS);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)(47000 + to)),
                                 .sin_addr.s_addr = htonl(0x7f000001) };
        size_t n = make(b, seq, (uint32_t)(rnd(&seed) % 8000));
        if (sendto(s, b, n, 0, (struct sockaddr *)&a, sizeof a) == (ssize_t)n)
            udp_sent[i]++;
        if (seq % 64 == 0)
            usleep(200);
    }
    close(s);
    return 0;
}

static int nfds(void)
{
    DIR *d = opendir("/proc/self/fd");
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d));)
        n += e->d_name[0] != '.';
    if (d)
        closedir(d);
    return n;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    int seconds = getenv("SOCK_SECONDS") ? atoi(getenv("SOCK_SECONDS")) : 60;
    /* loopback up (a test VM may have it down: as root, else as it is) */
    int ls = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    struct sockaddr_in *la = (struct sockaddr_in *)&r.ifr_addr;
    la->sin_family = AF_INET;
    la->sin_addr.s_addr = htonl(0x7f000001);
    ioctl(ls, SIOCSIFADDR, &r);
    if (ioctl(ls, SIOCGIFFLAGS, &r) == 0) {
        r.ifr_flags |= IFF_UP;
        ioctl(ls, SIOCSIFFLAGS, &r);
    }
    close(ls);
    int fds0 = nfds();
    end = time(0) + seconds;
    pthread_t ut[UNIX_THREADS], rt[UDP_PAIRS], st[UDP_PAIRS];
    for (int i = 0; i < UDP_PAIRS; i++) {
        int s = socket(AF_INET, SOCK_DGRAM, 0), big = 1 << 20;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)(47000 + i)),
                                 .sin_addr.s_addr = htonl(0x7f000001) };
        if (bind(s, (struct sockaddr *)&a, sizeof a) < 0)
            complain("udp bind: errno %lu", (unsigned long)errno, 0, 0);
        udp_sock[i] = s;
        pthread_create(&rt[i], 0, udp_recv, (void *)(intptr_t)i);
    }
    for (int i = 0; i < UDP_PAIRS; i++)
        pthread_create(&st[i], 0, udp_send, (void *)(intptr_t)i);
    for (int i = 0; i < UNIX_THREADS; i++)
        pthread_create(&ut[i], 0, unix_worker, (void *)(intptr_t)i);
    for (int i = 0; i < UNIX_THREADS; i++)
        pthread_join(ut[i], 0);
    for (int i = 0; i < UDP_PAIRS; i++) {
        pthread_join(st[i], 0);
        pthread_join(rt[i], 0);
    }
    uint64_t sent = 0, got = 0;
    for (int i = 0; i < UDP_PAIRS; i++)
        sent += udp_sent[i], got += udp_got[i];
    printf("sockstresstest: (udp: %llu datagrams sent, %llu arrived)\n", (unsigned long long)sent,
           (unsigned long long)got);
    int fds1 = nfds();
    printf("sockstresstest: (%d problems; fds %d before, %d after)\n", bad, fds0, fds1);
    int ok = !bad && fds1 == fds0 && got > 1000 && got <= sent;
    printf("sockstresstest: %s\n", ok ? "ok" : "FAIL");
    return !ok;
}

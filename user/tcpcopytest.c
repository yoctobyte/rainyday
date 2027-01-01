/* Rainyday: TCP copies straight between the user and its rings (ticket
   0164). Over lo: a stream written in every way (write, writev, send,
   sendmsg) and read in every way (read, readv, recv, recvmsg, peeked at,
   MSG_WAITALL), in odd sizes, many times round the ring, is what was sent;
   a bad address is EFAULT and loses nothing, sends nothing. Then
   where the copy sleeps, in a page a FUSE server (this test) holds back:
   another reader takes the data meanwhile, or more comes in and goes
   round the ring, or the peer resets the connection; each byte is still
   read once, in its place. A write asleep so: another writer's bytes come
   after its own, whole. (Linux keeps the second reader waiting: there
   that part is left out.) Prints "tcpcopytest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("tcpcopytest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static unsigned char pat(unsigned long i) { return (unsigned char)(i * 7 + (i >> 8) * 3 + (i >> 16) * 5); }

static int same(const unsigned char *p, size_t n, unsigned long at)
{
    for (size_t i = 0; i < n; i++)
        if (p[i] != pat(at + i))
            return 0;
    return 1;
}

static void pair(int fd[2])
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t al = sizeof a;
    int l = socket(AF_INET, SOCK_STREAM, 0);
    check("listen", bind(l, (void *)&a, al) == 0 && listen(l, 1) == 0 && getsockname(l, (void *)&a, &al) == 0);
    fd[0] = socket(AF_INET, SOCK_STREAM, 0);
    check("connect", connect(fd[0], (void *)&a, al) == 0 && (fd[1] = accept(l, 0, 0)) >= 0);
    close(l);
}

/* n bytes of the stream from place at on */
static void put(int fd, unsigned long at, size_t n)
{
    static unsigned char b[150000];
    while (n) {
        size_t k = n < sizeof b ? n : sizeof b;
        for (size_t i = 0; i < k; i++)
            b[i] = pat(at + i);
        static int turn;
        size_t cut = k / 3;
        struct iovec v[3] = { { b, cut }, { b, 0 }, { b + cut, k - cut } };
        struct msghdr m = { .msg_iov = v, .msg_iovlen = 3 };
        turn++;
        ssize_t w = turn % 4 == 0 ? write(fd, b, k) : turn % 4 == 1 ? writev(fd, v, 3) : turn % 4 == 2 ? send(fd, b, k, 0)
                                                                                      : sendmsg(fd, &m, 0);
        if (w != (ssize_t)k) {          /* (blocking: all of it) */
            check("write", 0);
            return;
        }
        at += (unsigned long)w, n -= (size_t)w;
    }
}

static void waits(int fd, int n)        /* until so much is there to read */
{
    int have = 0;
    for (int i = 0; i < 1000 && ioctl(fd, FIONREAD, &have) == 0 && have < n; i++)
        usleep(5000);
    check("it came", have >= n);
}

#define TOTAL (6ul << 20)
static void ways(void)
{
    int fd[2];
    pair(fd);
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        close(fd[1]);
        unsigned seed = 5;
        for (unsigned long at = 0; at < TOTAL;) {
            size_t n = 1 + (size_t)rand_r(&seed) % 90000;
            n = n < TOTAL - at ? n : TOTAL - at;
            put(fd[0], at, n);
            at += n;
        }
        _exit(bad);
    }
    close(fd[0]);
    static unsigned char b[200000];
    unsigned seed = 9;
    unsigned long at = 0;
    for (int turn = 0;; turn++) {
        size_t n = 1 + (size_t)rand_r(&seed) % (turn % 8 ? 3000 : sizeof b);
        size_t cut = (size_t)rand_r(&seed) % (n + 1), cut2 = cut + (size_t)rand_r(&seed) % (n - cut + 1);
        struct iovec v[4] = { { b, cut }, { b + cut, 0 }, { b + cut, cut2 - cut }, { b + cut2, n - cut2 } };
        struct msghdr m = { .msg_iov = v, .msg_iovlen = 4 };
        ssize_t r;
        switch (turn % 6) {
        case 0: r = read(fd[1], b, n); break;
        case 1: r = readv(fd[1], v, 4); break;
        case 2: r = recvmsg(fd[1], &m, 0); break;
        case 3: r = recv(fd[1], b, n, MSG_WAITALL); if (r != (ssize_t)n) check("MSG_WAITALL", at + (unsigned long)r == TOTAL); break;
        case 4: r = recvmsg(fd[1], &m, MSG_PEEK); if (r > 0) { check("peeked", same(b, (size_t)r, at)); r = recv(fd[1], b, (size_t)r, 0); } break;
        default: r = recv(fd[1], b, n, 0); break;
        }
        if (r <= 0) {
            check("the end", r == 0);
            break;
        }
        if (!same(b, (size_t)r, at)) {
            printf("tcpcopytest: FAIL what was sent (turn %d, %zd bytes at %lu)\n", turn, r, at);
            bad = 1;
            break;
        }
        at += (unsigned long)r;
    }
    check("all of it", at == TOTAL);
    close(fd[1]);
    int st;
    check("the sender", waitpid(p, &st, 0) == p && st == 0);
}

static void addresses(void)
{
    int fd[2];
    pair(fd);
    put(fd[0], 0, 3000);
    waits(fd[1], 3000);
    unsigned char b[3000];
    char *no = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check("munmap", munmap(no + 4096, 4096) == 0);
    check("read: EFAULT", read(fd[1], no + 4096, 100) == -1 && errno == EFAULT);
    check("recv: EFAULT", recv(fd[1], no + 4096, 100, 0) == -1 && errno == EFAULT);
    struct iovec v[2] = { { b, 100 }, { no + 4096, 100 } };
    struct msghdr m = { .msg_iov = v, .msg_iovlen = 2 };
    check("recvmsg: EFAULT", recvmsg(fd[1], &m, 0) == -1 && errno == EFAULT);
    check("nothing lost", recv(fd[1], b, sizeof b, 0) == 3000 && same(b, 3000, 0));
    check("write: EFAULT", write(fd[0], no + 4096, 100) == -1 && errno == EFAULT);
    check("send: EFAULT", send(fd[0], no + 4096, 100, 0) == -1 && errno == EFAULT);
    struct iovec w = { no + 4096, 100 };
    m.msg_iov = &w, m.msg_iovlen = 1;
    check("sendmsg: EFAULT", sendmsg(fd[0], &m, 0) == -1 && errno == EFAULT);
    put(fd[0], 3000, 100);
    waits(fd[1], 100);
    check("nothing sent", recv(fd[1], b, sizeof b, 0) == 100 && same(b, 100, 3000));
    close(fd[0]);
    close(fd[1]);
}

/* MSG_TRUNC: the bytes are thrown away, not copied; no buffer is needed */
static void thrown(void)
{
    int fd[2];
    unsigned char b[1000];
    pair(fd);
    put(fd[0], 0, 100000);
    waits(fd[1], 100);
    memset(b, 1, sizeof b);
    check("peek, not copied", recv(fd[1], b, 50, MSG_PEEK | MSG_TRUNC) == 50 && b[0] == 1 && b[49] == 1);
    check("50 thrown away", recv(fd[1], b, 50, MSG_TRUNC) == 50 && b[0] == 1 && b[49] == 1);
    check("those after them", recv(fd[1], b, 50, MSG_WAITALL) == 50 && same(b, 50, 50));
    check("without a buffer", recv(fd[1], 0, 60000, MSG_TRUNC | MSG_WAITALL) == 60000);
    check("... those after", recv(fd[1], b, 1000, MSG_WAITALL) == 1000 && same(b, 1000, 60100));
    struct iovec v[2] = { { b, 300 }, { b + 300, 300 } };
    struct msghdr m = { .msg_iov = v, .msg_iovlen = 2 };
    memset(b, 1, sizeof b);
    check("recvmsg", recvmsg(fd[1], &m, MSG_TRUNC | MSG_WAITALL) == 600 && b[0] == 1 && b[599] == 1);
    check("... those after", recv(fd[1], b, 1000, MSG_WAITALL) == 1000 && same(b, 1000, 61700));
    waits(fd[1], 100000 - 62700);
    check("no more than there is", recv(fd[1], 0, 1 << 20, MSG_TRUNC | MSG_DONTWAIT) == 100000 - 62700 &&
                                       recv(fd[1], 0, 9, MSG_TRUNC | MSG_DONTWAIT) == -1 && errno == EAGAIN);
    close(fd[0]);
    check("the end", recv(fd[1], 0, 9, MSG_TRUNC) == 0);
    close(fd[1]);
}

/* ---- a file whose pages come when the test says so ---- */

#define FILES 8
#define DIR "/tmp/tcpcopy.d"
static int asked[2], gate[2];           /* the server: a page is wanted; it may go out */

static void answer(int fd, unsigned long long id, int error, const void *p, size_t n)
{
    char o[8192];
    struct fuse_out_header h = { .len = (unsigned)(sizeof h + n), .error = error, .unique = id };
    memcpy(o, &h, sizeof h);
    if (n)
        memcpy(o + sizeof h, p, n);
    if (write(fd, o, sizeof h + n) < 0 && errno != ENOENT)
        printf("tcpcopytest: the server's answer (errno %d)\n", errno);
}

static void attr(unsigned long long id, struct fuse_attr *a)
{
    a->ino = id;
    a->mode = id == 1 ? S_IFDIR | 0755 : S_IFREG | 0644;
    a->nlink = 1;
    a->size = id == 1 ? 0 : 4096;
    a->blksize = 4096;
}

static void serve(int fd)
{
    static char in[1 << 18];
    for (;;) {
        ssize_t n = read(fd, in, sizeof in);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < (ssize_t)sizeof(struct fuse_in_header))
            _exit(0);
        struct fuse_in_header *h = (void *)in;
        const char *arg = in + sizeof *h;
        switch (h->opcode) {
        case FUSE_INIT: {
            struct fuse_init_out o = { .major = 7, .minor = 31, .max_write = 65536 };
            answer(fd, h->unique, 0, &o, sizeof o);
            break;
        }
        case FUSE_LOOKUP: {
            struct fuse_entry_out e = { .nodeid = 2 + (unsigned)(arg[0] - 'a') };
            if (arg[0] < 'a' || arg[0] >= 'a' + FILES || arg[1]) {
                answer(fd, h->unique, -ENOENT, 0, 0);
                break;
            }
            attr(e.nodeid, &e.attr);
            answer(fd, h->unique, 0, &e, sizeof e);
            break;
        }
        case FUSE_GETATTR: {
            struct fuse_attr_out o = { 0 };
            attr(h->nodeid, &o.attr);
            answer(fd, h->unique, 0, &o, sizeof o);
            break;
        }
        case FUSE_OPEN: case FUSE_OPENDIR: {
            struct fuse_open_out o = { 0 };
            answer(fd, h->unique, 0, &o, sizeof o);
            break;
        }
        case FUSE_READ: {
            static char page[4096];
            char c = 0;
            if (write(asked[1], &c, 1) != 1 || read(gate[0], &c, 1) != 1)
                _exit(1);
            answer(fd, h->unique, 0, page, ((struct fuse_read_in *)arg)->offset ? 0 : sizeof page);
            break;
        }
        case FUSE_FORGET: case FUSE_BATCH_FORGET:
            break;
        case FUSE_RELEASE: case FUSE_RELEASEDIR: case FUSE_FLUSH:
            answer(fd, h->unique, 0, 0, 0);
            break;
        default:
            answer(fd, h->unique, -ENOSYS, 0, 0);
        }
    }
}

static unsigned char *held(int i)       /* a page that is not there until the gate opens */
{
    char path[64];
    snprintf(path, sizeof path, DIR "/%c", 'a' + i);
    int f = open(path, O_RDONLY);
    unsigned char *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, f, 0);
    check("a held page", f >= 0 && p != MAP_FAILED);
    close(f);
    return p;
}

/* a child reads n bytes into a held page: it sleeps in its copy when this returns.
   It leaves 0 if they were the stream's from place at on, 2 for a reset */
static pid_t sleeper(int fd, int other, int file, size_t n, unsigned long at)
{
    unsigned char *p = held(file);
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        close(other);                   /* (or its close by the test is not the last) */
        ssize_t r = recv(fd, p, n, 0);
        if (r < 0)
            _exit(errno == ECONNRESET ? 2 : 3);
        _exit(r != (ssize_t)n ? 4 : same(p, n, at) ? 0 : 5);
    }
    struct pollfd w = { asked[0], POLLIN, 0 };
    char b;
    check("it sleeps in the copy", poll(&w, 1, 5000) == 1 && read(asked[0], &b, 1) == 1);
    munmap(p, 4096);
    return c;
}

/* the same with a write of n bytes from it: 0 if all went, 2 told of a reset */
static pid_t writer(int fd, int other, int file, size_t n)
{
    unsigned char *p = held(file);
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        close(other);                   /* (or its close by the test is not the last) */
        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
        _exit(r == (ssize_t)n ? 0 : r < 0 && (errno == ECONNRESET || errno == EPIPE) ? 2 : 3);
    }
    struct pollfd w = { asked[0], POLLIN, 0 };
    char b;
    check("the write sleeps in its copy", poll(&w, 1, 5000) == 1 && read(asked[0], &b, 1) == 1);
    munmap(p, 4096);
    return c;
}

static int woken(pid_t c)
{
    char b = 0;
    int st = -1;
    check("the gate", write(gate[1], &b, 1) == 1);
    for (int i = 0; i < 1000 && waitpid(c, &st, WNOHANG) == 0; i++)
        usleep(10000);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void sleeping(void)
{
    int fd[2], r;
    static unsigned char b[300000];
    char opt[100];
    int dev = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    if (dev < 0 || pipe(asked) < 0 || pipe(gate) < 0) {
        printf("tcpcopytest: (no /dev/fuse: the sleeping copy not tested)\n");
        return;
    }
    mkdir(DIR, 0755);
    snprintf(opt, sizeof opt, "fd=%d,rootmode=40000,user_id=0,group_id=0", dev);
    check("mount", mount("tcpcopy", DIR, "fuse", MS_NOSUID | MS_NODEV, opt) == 0);
    fflush(stdout);
    pid_t server = fork();
    if (server == 0)
        serve(dev);
    close(dev);

    /* another reader takes the first 500 of 2000 meanwhile */
    pair(fd);
    put(fd[0], 0, 2000);
    waits(fd[1], 2000);
    pid_t c = sleeper(fd[1], fd[0], 0, 1000, 500);
    check("another reads meanwhile", recv(fd[1], b, 500, MSG_DONTWAIT) == 500 && same(b, 500, 0));
    check("the sleeper: what comes after", (r = woken(c)) == 0);
    check("the rest", recv(fd[1], b, 2000, MSG_DONTWAIT) == 500 && same(b, 500, 1500));

    /* all of it: the sleeper waits for more */
    put(fd[0], 2000, 100);
    waits(fd[1], 100);
    c = sleeper(fd[1], fd[0], 1, 100, 2100);
    check("another takes all", recv(fd[1], b, 500, MSG_DONTWAIT) == 100 && same(b, 100, 2000));
    char g = 0;
    check("the gate", write(gate[1], &g, 1) == 1);
    usleep(50000);
    put(fd[0], 2100, 100);
    int st = -1;
    check("the sleeper: the next", waitpid(c, &st, 0) == c && st == 0);

    /* more comes in, a good part of the smallest ring (64 KiB on 32-bit ports): it does not go over what is being read */
    unsigned long at = 2200;
    put(fd[0], at, 4000);
    waits(fd[1], 4000);
    c = sleeper(fd[1], fd[0], 2, 4000, at);
    put(fd[0], at + 4000, 40000);
    waits(fd[1], 44000);
    check("more came in", woken(c) == 0);
    check("... and is read", recv(fd[1], b, 40000, MSG_WAITALL) == 40000 && same(b, 40000, at + 4000));
    at += 44000;

    /* the peer resets: the data read, or the reset told; no more than that */
    put(fd[0], at, 1000);
    waits(fd[1], 1000);
    c = sleeper(fd[1], fd[0], 3, 1000, at);
    struct linger l = { 1, 0 };
    check("SO_LINGER", setsockopt(fd[0], SOL_SOCKET, SO_LINGER, &l, sizeof l) == 0);
    close(fd[0]);
    usleep(50000);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(1), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    check("no new connection from it", connect(fd[1], (void *)&a, sizeof a) == -1);
    struct pollfd h = { fd[1], POLLIN, 0 };
    check("it was reset", poll(&h, 1, 1000) == 1 && (h.revents & POLLHUP));
    r = woken(c);
    check("reset meanwhile", r == 0 || r == 2);
    close(fd[1]);

    /* the ring grows meanwhile (it starts with 16 KiB), twice where it may,
       and what is being read lies around its end */
    pair(fd);
    put(fd[0], 0, 15000);
    check("the ring's end", recv(fd[1], b, 15000, MSG_WAITALL) == 15000 && same(b, 15000, 0));
    put(fd[0], 15000, 3000);
    waits(fd[1], 3000);
    c = sleeper(fd[1], fd[0], 6, 3000, 15000);
    put(fd[0], 18000, 40000);
    waits(fd[1], 43000);
    int more = sizeof(long) == 8 ? 100000 : 10000;
    put(fd[0], 58000, (size_t)more);
    waits(fd[1], 43000 + more);
    check("the ring grew", woken(c) == 0);
    check("... and all is there", recv(fd[1], b, 40000 + (size_t)more, MSG_WAITALL) == 40000 + more &&
                                  same(b, 40000 + (size_t)more, 18000));
    close(fd[0]);
    close(fd[1]);

    /* a write asleep in its copy (of zeros): what was sent before is read
       and acknowledged; another writer waits for its turn */
    pair(fd);
    put(fd[0], 0, 2000);
    c = writer(fd[0], fd[1], 4, 1000);
    waits(fd[1], 2000);
    check("before it", recv(fd[1], b, sizeof b, 0) == 2000 && same(b, 2000, 0));
    fflush(stdout);
    pid_t c2 = fork();
    if (c2 == 0) {
        bad = 0;
        put(fd[0], 2000, 500);
        _exit(bad);
    }
    struct pollfd in = { fd[1], POLLIN, 0 };
    check("nothing until it is there", poll(&in, 1, 60) == 0);
    check("the write", woken(c) == 0);
    check("the other", waitpid(c2, &st, 0) == c2 && st == 0);
    int z = 0;
    check("both", recv(fd[1], b, 1500, MSG_WAITALL) == 1500 && recv(fd[1], b + 1500, 100, MSG_DONTWAIT) == -1);
    while (z < 1000 && b[z] == 0)
        z++;
    check("each whole, in turn", z == 1000 && same(b + 1000, 500, 2000));

    /* reset while a write sleeps */
    c = writer(fd[0], fd[1], 5, 1000);
    check("SO_LINGER", setsockopt(fd[1], SOL_SOCKET, SO_LINGER, &l, sizeof l) == 0);
    close(fd[1]);
    usleep(50000);
    r = woken(c);
    check("reset meanwhile: the write told", r == 2);
    check("... and those after", send(fd[0], b, 1, MSG_NOSIGNAL) == -1 && errno == EPIPE);
    close(fd[0]);

    check("umount", umount(DIR) == 0);
    waitpid(server, 0, 0);
    rmdir(DIR);
}

int main(void)
{
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
    ways();
    addresses();
    thrown();
    struct utsname u;
    uname(&u);
    if (access("/proc/sys/debug/probe", F_OK) == 0 || strstr(u.version, "ainyday") || strstr(u.release, "ainyday"))
        sleeping();
    else
        printf("tcpcopytest: (Linux: without the sleeping copy)\n");
    if (!bad)
        printf("tcpcopytest: ok\n");
    return bad;
}

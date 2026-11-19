/* Rainyday: a descriptor closed while another thread is blocked in it
   (ticket 0023). A syscall that sleeps gives up the kernel's lock; close
   from another thread dropped the file, its pipe, socket or inode, and the
   sleeper woke on freed memory. Now a syscall holds the files it uses until
   it returns: the sleeper finishes on the file it started with, as on
   Linux. Each round, a thread blocks in one of:
     a pipe's read           (its fd closed, then a byte written: it reads it)
     a unix stream's read    (the same)
     a tcp socket's recv     (the same, over loopback)
     a unix datagram sendto  (to a full socket, which is then closed:
                              ECONNREFUSED or EPIPE, never a crash)
     a FIFO's read           (the FIFO unlinked and its fd closed; a signal)
     a tun device's read     (its fd closed; a signal; if there is a tun)
     a loop device's reads   (LOOP_CLR_FD from the main thread: every read
                              gives the file's bytes, nothing, or an error;
                              as root, if there are loop devices)
   and the main thread closes under it. Also: an epoll entry goes with its
   file's last close, so a new file the kernel happens to make at the old
   one's address, under the same descriptor, is not taken for it (no event
   with the old entry's data, and EPOLL_CTL_ADD of it is not EEXIST). Best run with kmalloc.poison=1,
   which fills freed kernel blocks so a use after free shows.
   closetest [SECONDS] (default 3). Prints "closetest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/loop.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum { READ, SENDTO };

struct job {
    int op, fd;
    struct sockaddr_un to;
    socklen_t tolen;
    char got;
    long r;
    int err;
    volatile int done;
};

static int bad;
static unsigned seed = 1;

static void fail(const char *kind, const char *what, const struct job *j)
{
    printf("closetest: FAIL %s: %s (r %ld, errno %d)\n", kind, what, j ? j->r : 0L, j ? j->err : errno);
    bad = 1;
}

static void on_usr1(int sig)
{
    (void)sig;
}

static void *run(void *arg)
{
    struct job *j = arg;
    if (j->op == READ)
        j->r = read(j->fd, &j->got, 1);
    else
        j->r = sendto(j->fd, "d", 1, 0, (struct sockaddr *)&j->to, j->tolen);
    j->err = errno;
    j->done = 1;
    return 0;
}

/* up to 3 ms: long enough, mostly, for the thread to be asleep in it */
static void pause_a_little(void)
{
    seed = seed * 1103515245 + 12345;
    usleep(200 + (seed >> 16) % 2800);
}

static void start(pthread_t *t, struct job *j)
{
    j->done = 0;
    j->r = -2;
    pthread_create(t, 0, run, j);
    pause_a_little();
}

/* signals the thread out of its sleep (if it is still in one), then joins */
static void finish(pthread_t t, struct job *j)
{
    for (int i = 0; !j->done && i < 2000; i++) {
        pthread_kill(t, SIGUSR1);
        usleep(1000);
    }
    if (!j->done) {
        fail("join", "a thread never came back", j);
        exit(1);
    }
    pthread_join(t, 0);
}

/* read on rd; rd closed meanwhile, then a byte written to wr: read gets it */
static void read_then_close(const char *kind, int rd, int wr)
{
    struct job j = { .op = READ, .fd = rd };
    pthread_t t;
    start(&t, &j);
    close(rd);
    pause_a_little();
    /* (EPIPE: the close came before the read began, and was the last) */
    int wrote = write(wr, "x", 1) == 1;
    if (!wrote && errno != EPIPE && errno != ECONNRESET)
        fail(kind, "write", 0);
    finish(t, &j);
    close(wr);
    /* the byte, or (closed before the read began) EBADF */
    if (!(wrote && j.r == 1 && j.got == 'x') && !(j.r == -1 && (j.err == EBADF || j.err == EINTR)))
        fail(kind, "read under a close: not the byte written", &j);
}

static void round_pipe(void)
{
    int p[2];
    if (pipe(p) < 0)
        return fail("pipe", "pipe", 0);
    read_then_close("pipe", p[0], p[1]);
}

static void round_unix_stream(void)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        return fail("unix stream", "socketpair", 0);
    read_then_close("unix stream", sv[0], sv[1]);
}

/* lo up (the units boot without it) */
static void lo_up(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    strcpy(ifr.ifr_name, "lo");
    if (s >= 0 && ioctl(s, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &ifr);
    }
    if (s >= 0)
        close(s);
}

static void round_tcp(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t n = sizeof a;
    if (l < 0 || bind(l, (struct sockaddr *)&a, sizeof a) < 0 || listen(l, 1) < 0 ||
        getsockname(l, (struct sockaddr *)&a, &n) < 0)
        return fail("tcp", "listen", 0);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0 || connect(c, (struct sockaddr *)&a, sizeof a) < 0)
        return fail("tcp", "connect", 0);
    int s = accept(l, 0, 0);
    close(l);
    if (s < 0)
        return fail("tcp", "accept", 0);
    read_then_close("tcp", c, s);
}

static void round_unix_dgram(int i)
{
    struct job j = { .op = SENDTO };
    j.to.sun_family = AF_UNIX;
    int len = snprintf(j.to.sun_path + 1, sizeof j.to.sun_path - 1, "closetest%d.%d", getpid(), i);
    j.tolen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + len);
    int r = socket(AF_UNIX, SOCK_DGRAM, 0), s = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (r < 0 || s < 0 || bind(r, (struct sockaddr *)&j.to, j.tolen) < 0)
        return fail("unix dgram", "socket", 0);
    for (int k = 0; k < 100000; k++)    /* fill r's queue */
        if (sendto(s, "f", 1, MSG_DONTWAIT, (struct sockaddr *)&j.to, j.tolen) < 0)
            break;
    j.fd = s;
    pthread_t t;
    start(&t, &j);
    close(r);                           /* the one it waits on goes */
    if (i & 1)
        close(s);                       /* and every other round its own fd too */
    finish(t, &j);
    if (!(i & 1))
        close(s);
    if (j.r != 1 && !(j.r == -1 && (j.err == ECONNREFUSED || j.err == EPIPE || j.err == EINTR ||
                                    j.err == EBADF || j.err == ENOTCONN)))
        fail("unix dgram", "sendto to a socket closed under it", &j);
}

static void round_fifo(int i)
{
    char path[64];
    snprintf(path, sizeof path, "/tmp/closetest.fifo.%d", i);
    if (mkfifo(path, 0600) < 0)
        return fail("fifo", "mkfifo", 0);
    int fd = open(path, O_RDWR);
    if (fd < 0)
        return fail("fifo", "open", 0);
    struct job j = { .op = READ, .fd = fd };
    pthread_t t;
    start(&t, &j);
    unlink(path);                       /* no name left: only the open file holds it */
    close(fd);
    finish(t, &j);
    if (j.r != -1 || (j.err != EINTR && j.err != EBADF))
        fail("fifo", "read of an unlinked, closed FIFO", &j);
}

static int round_tun(void)
{
    int fd = open("/dev/net/tun", O_RDWR);
    if (fd < 0)
        return 0;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    ifr.ifr_flags = IFF_TUN | IFF_NO_PI;
    if (ioctl(fd, TUNSETIFF, &ifr) < 0) {
        close(fd);
        return 0;
    }
    struct job j = { .op = READ, .fd = fd };
    pthread_t t;
    start(&t, &j);
    close(fd);
    finish(t, &j);
    if (j.r != -1 || (j.err != EINTR && j.err != EBADF && j.err != EBADFD))
        fail("tun", "read of a closed tun", &j);
    return 1;
}

/* the entry for a closed pipe end, and a new file in its place */
static void round_epoll(int i)
{
    int ep = epoll_create1(0), p[2];
    if (ep < 0 || pipe(p) < 0)
        return fail("epoll", "epoll_create1/pipe", 0);
    struct epoll_event e = { .events = EPOLLIN | EPOLLOUT, .data.u64 = 0xdead0000u + (unsigned)i };
    if (epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &e) < 0)
        return fail("epoll", "add", 0);
    int fd = p[0];
    close(p[0]);                        /* its last close: the entry goes */
    /* (the kernel's freed file block is the next one handed out: likely at
       the old address; a readable eventfd, or a pipe's read end, at fd) */
    int n, q[2] = { -1, -1 };
    if (i & 1) {
        n = eventfd(1, 0);
    } else {
        n = pipe(q) < 0 ? -1 : q[0];
        if (n >= 0 && write(q[1], "r", 1) != 1)
            fail("epoll", "write", 0);
    }
    if (n < 0)
        return fail("epoll", "eventfd/pipe", 0);
    if (n != fd) {
        dup2(n, fd);
        close(n);
    }
    struct epoll_event out;
    int r = epoll_wait(ep, &out, 1, 0);
    if (r != 0)
        fail("epoll", "a closed file's entry still reports (a new file at its address?)", 0);
    if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e) < 0)
        fail("epoll", "EPOLL_CTL_ADD of the new file", 0);
    else if (epoll_wait(ep, &out, 1, 0) != 1)
        fail("epoll", "the new file's own entry", 0);
    close(fd);
    if (q[1] >= 0)
        close(q[1]);
    close(p[1]);
    close(ep);
}

/* reads of a loop device while LOOP_CLR_FD lets its file go */
static int loop_fd = -2, loop_file = -1;
static volatile int loop_stop;

static void *loop_reader(void *arg)
{
    struct job *j = arg;
    char b[512];
    j->r = 0;
    for (unsigned k = 0; !loop_stop; k++) {
        /* (a different block each time: past the cache, into the file) */
        long r = pread(loop_fd, b, sizeof b, (off_t)(k % 128) * 512);
        if (r == (long)sizeof b) {
            for (int i = 0; i < (int)sizeof b; i++)
                if (b[i] != 'L') {
                    j->r = -3;
                    break;
                }
        } else if (r < 0 && errno != ENXIO && errno != EIO) {
            j->r = -1;
            j->err = errno;
        }
        if (j->r)
            break;
    }
    j->done = 1;
    return 0;
}

static int round_loop(void)
{
    if (loop_fd == -2) {                /* once: a free device and a 64 KiB file of 'L' */
        loop_fd = -1;
        int ctl = geteuid() == 0 ? open("/dev/loop-control", O_RDWR) : -1;
        int nr = ctl < 0 ? -1 : ioctl(ctl, LOOP_CTL_GET_FREE);
        if (ctl >= 0)
            close(ctl);
        if (nr < 0)
            return 0;
        char name[32];
        snprintf(name, sizeof name, "/dev/loop%d", nr);
        loop_fd = open(name, O_RDONLY);
        loop_file = open("/tmp/closetest.loop", O_RDWR | O_CREAT | O_TRUNC, 0600);
        char b[4096];
        memset(b, 'L', sizeof b);
        for (int i = 0; i < 16 && loop_file >= 0; i++)
            if (write(loop_file, b, sizeof b) != (long)sizeof b)
                fail("loop", "file", 0);
        unlink("/tmp/closetest.loop");
        if (loop_fd < 0 || loop_file < 0)
            return 0;
    }
    if (loop_fd < 0)
        return 0;
    if (ioctl(loop_fd, LOOP_SET_FD, loop_file) < 0) {
        fail("loop", "LOOP_SET_FD", 0);
        return 1;
    }
    struct job j = { .r = -2 };
    pthread_t t;
    loop_stop = 0;
    pthread_create(&t, 0, loop_reader, &j);
    pause_a_little();
    if (ioctl(loop_fd, LOOP_CLR_FD, 0) < 0)
        fail("loop", "LOOP_CLR_FD under reads", 0);
    pause_a_little();
    loop_stop = 1;
    pthread_join(t, 0);
    if (j.r == -3)
        fail("loop", "a read under LOOP_CLR_FD: not the file's bytes", &j);
    else if (j.r)
        fail("loop", "a read under LOOP_CLR_FD", &j);
    return 1;
}

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 3;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr1;            /* (no SA_RESTART: the sleep ends EINTR) */
    sigaction(SIGUSR1, &sa, 0);
    signal(SIGPIPE, SIG_IGN);
    seed = (unsigned)getpid();
    lo_up();
    time_t end = time(0) + seconds;
    int rounds = 0, tun = 0, loop = 0;
    while (!bad && time(0) < end) {
        round_pipe();
        round_unix_stream();
        round_tcp();
        round_unix_dgram(rounds);
        round_fifo(rounds);
        tun |= round_tun();
        round_epoll(rounds);
        loop |= round_loop();
        rounds++;
    }
    if (bad)
        return 1;
    printf("closetest: ok (%d rounds%s%s)\n", rounds, tun ? "" : "; no tun here",
           loop ? "" : "; no loop devices here");
    return 0;
}

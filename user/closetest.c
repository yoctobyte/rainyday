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
   and the main thread closes under it. Best run with kmalloc.poison=1,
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
    int rounds = 0, tun = 0;
    while (!bad && time(0) < end) {
        round_pipe();
        round_unix_stream();
        round_tcp();
        round_unix_dgram(rounds);
        round_fifo(rounds);
        tun |= round_tun();
        rounds++;
    }
    if (bad)
        return 1;
    printf("closetest: ok (%d rounds%s)\n", rounds, tun ? "" : "; no tun here");
    return 0;
}

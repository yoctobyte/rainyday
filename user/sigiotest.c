/* Rainyday: O_ASYNC on sockets and pipes. FIOASYNC or F_SETFL O_ASYNC, with
   F_SETOWN, makes a socket send SIGIO to its owner when data comes
   (nginx sets it on the socketpair to each worker and fails to spawn
   the worker without it). A unix socketpair and TCP on loopback; F_GETOWN;
   no signal once the flag is off; F_SETFL reports the flag; a pipe's read
   end with F_SETSIG's signal in SIGIO's place, its write end told of room
   (LTP's fcntl31). Runs on Linux the same. Prints "sigiotest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int bad;
static volatile sig_atomic_t ios;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("sigiotest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static void on_io(int s) { (void)s; ios++; }
static volatile sig_atomic_t usr1s;
static void on_usr1(int s) { (void)s; usr1s++; }

static void wait_io(int want)
{
    for (int i = 0; i < 200 && ios < want; i++)
        usleep(5000);
}

int main(void)
{
    signal(SIGIO, on_io);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    int on = 1;
    CHECK(ioctl(sv[0], FIOASYNC, &on) == 0, "FIOASYNC");
    CHECK(fcntl(sv[0], F_SETOWN, getpid()) == 0 && fcntl(sv[0], F_GETOWN) == getpid(), "F_SETOWN/F_GETOWN");
    CHECK(fcntl(sv[0], F_GETFL) & O_ASYNC, "O_ASYNC reported");
    struct f_owner_ex ex = { 0 };
    CHECK(fcntl(sv[0], F_GETOWN_EX, &ex) == 0 && ex.type == F_OWNER_PID && ex.pid == getpid(), "F_GETOWN_EX");
    CHECK(write(sv[1], "x", 1) == 1, "write");
    wait_io(1);
    CHECK(ios >= 1, "SIGIO for data on a unix socket (%d)", (int)ios);
    char c;
    if (read(sv[0], &c, 1) != 1) bad = 1;

    on = 0;
    CHECK(ioctl(sv[0], FIOASYNC, &on) == 0 && !(fcntl(sv[0], F_GETFL) & O_ASYNC), "FIOASYNC off");
    int before = ios;
    if (write(sv[1], "y", 1) != 1) bad = 1;
    usleep(50000);
    CHECK(ios == before, "no SIGIO with the flag off");

    /* TCP on loopback, by F_SETFL (lo up first: a test system may start with it down) */
    struct ifreq ifr = { .ifr_name = "lo" };
    int c0 = socket(AF_INET, SOCK_DGRAM, 0);
    if (c0 >= 0 && ioctl(c0, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
        ifr.ifr_flags |= IFF_UP;
        ioctl(c0, SIOCSIFFLAGS, &ifr);
    }
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t al = sizeof a;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    CHECK(bind(l, (void *)&a, sizeof a) == 0 && listen(l, 1) == 0 && getsockname(l, (void *)&a, &al) == 0, "listen");
    int cl = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(connect(cl, (void *)&a, sizeof a) == 0, "connect");
    int s = accept(l, 0, 0);
    CHECK(fcntl(s, F_SETOWN, getpid()) == 0 && fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_ASYNC) == 0, "F_SETFL O_ASYNC");
    before = ios;
    if (write(cl, "z", 1) != 1) bad = 1;
    wait_io(before + 1);
    CHECK(ios > before, "SIGIO for data on a TCP socket");
    long r9 = fcntl(s, F_SETOWN, 999999);
    CHECK(r9 == -1 && errno == ESRCH, "F_SETOWN to no process (%ld)", r9);

    /* a pipe: the read end told of data by F_SETSIG's SIGUSR1, the write end of room by SIGIO */
    signal(SIGUSR1, on_usr1);
    int pf[2];
    CHECK(pipe(pf) == 0, "pipe");
    CHECK(fcntl(pf[0], F_SETFL, O_ASYNC) == 0 && fcntl(pf[0], F_SETOWN, getpid()) == 0, "pipe O_ASYNC, F_SETOWN");
    CHECK(fcntl(pf[0], F_SETSIG, SIGUSR1) == 0 && fcntl(pf[0], F_GETSIG) == SIGUSR1, "F_SETSIG/F_GETSIG");
    CHECK(fcntl(pf[0], F_SETSIG, 65) == -1 && errno == EINVAL, "F_SETSIG past the last signal");
    if (write(pf[1], "p", 1) != 1) bad = 1;
    for (int i = 0; i < 200 && !usr1s; i++)
        usleep(5000);
    CHECK(usr1s >= 1, "F_SETSIG's signal for data in a pipe");
    int inq = -1;
    CHECK(ioctl(pf[0], FIONREAD, &inq) == 0 && inq == 1, "FIONREAD on a pipe (%d)", inq);
    CHECK(fcntl(pf[1], F_SETFL, O_ASYNC) == 0 && fcntl(pf[1], F_SETOWN, getpid()) == 0, "write end O_ASYNC");
    before = ios;
    if (read(pf[0], &c, 1) != 1) bad = 1;
    wait_io(before + 1);
    CHECK(ios > before, "SIGIO for room in a pipe");

    if (!bad)
        printf("sigiotest: ok\n");
    return bad;
}

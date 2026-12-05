/* ttytest: terminals, as a program sees them.
   - a pseudo-terminal pair: posix_openpt, unlockpt, ptsname, the slave
     opens; isatty says yes for it and no for a pipe;
   - termios both ways: the old ioctls (TCGETS, 36 bytes) and termios2
     (TCGETS2, 44 bytes, with the speeds; what glibc 2.42 and later use for
     tcgetattr), agreeing with each other;
   - speeds: cfsetospeed(B115200) reads back; an arbitrary speed (BOTHER)
     set through TCSETS2 reads back;
   - canonical input: a line typed at the master is read whole at the slave
     and echoed back; raw mode returns bytes as they come;
   - tcgetpgrp, tcsetpgrp, TIOCGSID of a terminal that is not one's
     controlling one: ENOTTY (an ash started there turns job control off);
   - an ioctl a terminal does not know: ENOTTY.
   Passes on Linux too. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/vfs.h>

/* the kernel's structures (glibc's struct termios is another shape, and
   asm/termbits.h cannot be included beside <termios.h>) */
#define K_TCGETS2 0x802C542A              /* _IOR('T', 0x2A, struct termios2) */
#define K_TCSETS2 0x402C542B
#define K_CBAUD 0010017                 /* the speed bits in c_cflag, as the kernel keeps them */
#define K_B115200 0010002
#define K_BOTHER 0010000                /* (glibc 2.42 on: B115200 is 115200, not these bits) */
struct kt2 {
    unsigned c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_line, c_cc[19];
    unsigned c_ispeed, c_ospeed;
};
struct kt1 {
    unsigned c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_line, c_cc[19];
};

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("ttytest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

/* read what is there within a short while */
static int drain(int fd, char *buf, int n)
{
    int got = 0;
    for (int tries = 0; tries < 50 && got < n; tries++) {
        int r = (int)read(fd, buf + got, (size_t)(n - got));
        if (r > 0)
            got += r;
        else
            usleep(10000);
        if (got && buf[got - 1] == '\n')
            break;
    }
    return got;
}

int main(void)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    check("posix_openpt", m >= 0);
    check("grantpt", grantpt(m) == 0);
    check("unlockpt", unlockpt(m) == 0);
    char *name = ptsname(m);
    check("ptsname", name && strncmp(name, "/dev/pts/", 9) == 0);
    int s = open(name, O_RDWR | O_NOCTTY);
    check("open the slave", s >= 0);
    check("isatty(slave)", isatty(s) == 1);
    int pfd[2];
    check("pipe", pipe(pfd) == 0);
    errno = 0;
    check("isatty(pipe) is no, ENOTTY", isatty(pfd[0]) == 0 && errno == ENOTTY);

    struct termios t;
    check("tcgetattr", tcgetattr(s, &t) == 0);
    struct kt1 a;
    struct kt2 b;
    check("TCGETS", ioctl(s, TCGETS, &a) == 0);
    check("K_TCGETS2", ioctl(s, K_TCGETS2, &b) == 0);
    check("the two agree", a.c_iflag == b.c_iflag && a.c_oflag == b.c_oflag &&
                           a.c_cflag == b.c_cflag && a.c_lflag == b.c_lflag &&
                           memcmp(a.c_cc, b.c_cc, sizeof a.c_cc) == 0);
    check("termios2 speed", b.c_ospeed == 38400 || b.c_ospeed == 9600 || b.c_ospeed == 115200);

    cfsetospeed(&t, B115200);
    cfsetispeed(&t, B115200);
    check("tcsetattr 115200", tcsetattr(s, TCSANOW, &t) == 0);
    struct termios t2;
    tcgetattr(s, &t2);
    check("115200 reads back", cfgetospeed(&t2) == B115200);
    ioctl(s, K_TCGETS2, &b);
    check("TCGETS2 says 115200", b.c_ospeed == 115200 && (b.c_cflag & K_CBAUD) == K_B115200);
    check("TCGETS says B115200", ioctl(s, TCGETS, &a) == 0 && (a.c_cflag & K_CBAUD) == K_B115200);

    b.c_cflag = (b.c_cflag & ~K_CBAUD) | K_BOTHER;
    b.c_ispeed = b.c_ospeed = 12345;
    check("TCSETS2 BOTHER", ioctl(s, K_TCSETS2, &b) == 0);
    struct kt2 c;
    ioctl(s, K_TCGETS2, &c);
    check("12345 reads back", c.c_ospeed == 12345 && (c.c_cflag & K_CBAUD) == K_BOTHER);

    /* canonical: a whole line, echoed */
    t.c_lflag |= ICANON | ECHO;
    t.c_oflag &= ~(tcflag_t)ONLCR;
    cfsetospeed(&t, B38400);
    cfsetispeed(&t, B38400);
    tcsetattr(s, TCSANOW, &t);
    fcntl(s, F_SETFL, O_NONBLOCK);
    fcntl(m, F_SETFL, O_NONBLOCK);
    check("write", write(m, "hel", 3) == 3);
    char buf[64];
    usleep(20000);
    check("no line yet", read(s, buf, sizeof buf) == -1 && errno == EAGAIN);
    check("write", write(m, "lo\n", 3) == 3);
    int n = drain(s, buf, sizeof buf);
    check("the line", n == 6 && memcmp(buf, "hello\n", 6) == 0);
    n = drain(m, buf, sizeof buf);
    check("echoed", n >= 5 && memcmp(buf, "hello", 5) == 0);

    /* raw: bytes as they come */
    cfmakeraw(&t);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    tcsetattr(s, TCSANOW, &t);
    check("write", write(m, "x", 1) == 1);
    usleep(20000);
    check("raw byte", read(s, buf, sizeof buf) == 1 && buf[0] == 'x');

    /* job control is only of one's controlling terminal: this slave was
       opened with O_NOCTTY */
    errno = 0;
    check("tcgetpgrp of another terminal: ENOTTY", tcgetpgrp(s) == -1 && errno == ENOTTY);
    errno = 0;
    check("tcsetpgrp of another terminal: ENOTTY", tcsetpgrp(s, getpgrp()) == -1 && errno == ENOTTY);
    pid_t sid;
    errno = 0;
    check("TIOCGSID of another terminal: ENOTTY", ioctl(s, TIOCGSID, &sid) == -1 && errno == ENOTTY);

    errno = 0;
    check("unknown ioctl: ENOTTY", ioctl(s, 0x54FF, 0) == -1 && errno == ENOTTY);

    /* TIOCGPTPEER: the slave opened from the master; the same terminal */
    int peer = ioctl(m, 0x5441, O_RDWR | O_NOCTTY | O_CLOEXEC);
    check("TIOCGPTPEER", peer >= 0 && isatty(peer) && (fcntl(peer, F_GETFD) & FD_CLOEXEC));
    struct statfs pfs;
    check("TIOCGPTPEER: on devpts", peer >= 0 && fstatfs(peer, &pfs) == 0 && pfs.f_type == 0x1cd1);
    char pn[64], sn[64];
    check("TIOCGPTPEER: the same pty", peer >= 0 && ttyname_r(peer, pn, sizeof pn) == 0 &&
                                       ttyname_r(s, sn, sizeof sn) == 0 && strcmp(pn, sn) == 0);
    if (peer >= 0)
        close(peer);

    /* how systemd tells a pty (terminal_is_pty_fd): the slave on devpts,
       the master by TIOCGPKT (packet mode: off) */
    struct statfs sfs;
    int pkt = -1;
    check("the slave: on devpts", fstatfs(s, &sfs) == 0 && sfs.f_type == 0x1cd1);
    check("TIOCGPKT on the master: 0", ioctl(m, TIOCGPKT, &pkt) == 0 && pkt == 0);
    errno = 0;
    check("TIOCGPKT on the slave: ENOTTY", ioctl(s, TIOCGPKT, &pkt) == -1 && errno == ENOTTY);

    /* a session leader's TIOCNOTTY frees the terminal: the session has
       none, and it can be taken again (systemd's terminal_detach_session,
       then terminal_new_session) */
    pid_t k = fork();
    if (k == 0) {
        signal(SIGHUP, SIG_IGN);
        int ok = setsid() > 0 && ioctl(s, TIOCSCTTY, 0) == 0 && open("/dev/tty", O_RDWR) >= 0;
        int dt = open("/dev/tty", O_RDWR | O_NOCTTY);
        ok = ok && dt >= 0 && ioctl(dt, TIOCNOTTY) == 0;
        errno = 0;
        ok = ok && open("/dev/tty", O_RDWR) == -1 && errno == ENXIO;
        ok = ok && ioctl(s, TIOCSCTTY, 0) == 0 && open("/dev/tty", O_RDWR) >= 0;
        errno = 0;
        int other = open("/dev/null", O_RDWR);
        ok = ok && ioctl(other, TIOCNOTTY) == -1 && errno == ENOTTY;
        _exit(ok ? 0 : 1);
    }
    int st = -1;
    check("TIOCNOTTY by the session leader: the terminal free again", waitpid(k, &st, 0) == k && st == 0);

    if (!bad)
        printf("ttytest: ok\n");
    return bad;
}

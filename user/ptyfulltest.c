/* ptyfulltest: a pty slave's writer when the master's ring is full (ticket
   0136). Bytes were dropped and the write still returned n. Now, as Linux:
   O_NONBLOCK gives a short count, then EAGAIN, and no POLLOUT; a blocking
   writer waits for the master's reader and nothing is lost. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/wait.h>

static int failed;

static void check(int ok, const char *what)
{
    printf("ptyfulltest: %s: %s\n", what, ok ? "ok" : "FAIL");
    failed |= !ok;
}

static int pollout(int fd)
{
    struct pollfd p = {fd, POLLOUT, 0};
    return poll(&p, 1, 0) == 1 && (p.revents & POLLOUT);
}

static long drain(int m, char *buf, long max)
{
    long got = 0;
    for (;;) {
        struct pollfd p = {m, POLLIN, 0};
        if (poll(&p, 1, 50) != 1 || got >= max)
            return got;
        long r = read(m, buf + got, max - got);
        if (r <= 0)
            return got;
        got += r;
    }
}

int main(void)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) {
        printf("ptyfulltest: master: %s FAIL\n", strerror(errno));
        return 1;
    }
    int s = open(ptsname(m), O_RDWR | O_NOCTTY);
    struct termios tio;
    tcgetattr(s, &tio);
    cfmakeraw(&tio);
    tcsetattr(s, TCSANOW, &tio);

    enum { BIG = 20000 };
    static char out[BIG], in[BIG + 100];
    for (int i = 0; i < BIG; i++)
        out[i] = 'a' + i % 26;

    /* O_NONBLOCK: short, then EAGAIN */
    fcntl(s, F_SETFL, O_NONBLOCK);
    long w1 = write(s, out, BIG);
    check(w1 > 0 && w1 < BIG, "nonblocking write is short");
    errno = 0;
    long w2 = write(s, out + w1, BIG - w1);
    check(w2 < 0 && errno == EAGAIN, "then EAGAIN");
    check(!pollout(s), "no POLLOUT when full");
    long got = drain(m, in, sizeof in);
    check(got == w1 && memcmp(in, out, w1) == 0, "master reads what was taken, no more");
    check(pollout(s), "POLLOUT after the master read");

    /* blocking: the writer waits, nothing lost */
    fcntl(s, F_SETFL, 0);
    pid_t c = fork();
    if (c == 0)
        _exit(write(s, out, BIG) == BIG ? 0 : 1);
    usleep(100000);
    got = 0;
    while (got < BIG) {
        long r = read(m, in + got, sizeof in - got);
        if (r <= 0)
            break;
        got += r;
    }
    int st = 0;
    waitpid(c, &st, 0);
    check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "blocking write returns all");
    check(got == BIG && memcmp(in, out, BIG) == 0, "master got every byte in order");

    printf(failed ? "ptyfulltest: FAIL\n" : "ptyfulltest: ok\n");
    return failed;
}

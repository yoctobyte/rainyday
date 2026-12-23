/* Rainyday: adjtimex, clock_adjtime, adjtime. Reading the state, who may
   change it, the clocks that cannot be adjusted. With "set" (as root, on
   a machine whose clock may move): a step, a slewed offset, a frequency
   correction, the status. Prints "timextest: ok".   timextest [set] */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/timex.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("timextest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* realtime minus monotonic, in ns */
static long long skew(void)
{
    struct timespec r, m;
    clock_gettime(CLOCK_REALTIME, &r);
    clock_gettime(CLOCK_MONOTONIC, &m);
    return (r.tv_sec - m.tv_sec) * 1000000000LL + (r.tv_nsec - m.tv_nsec);
}

int main(int argc, char **argv)
{
    struct timex t;
    memset(&t, 0, sizeof t);
    int r = adjtimex(&t);
    check("read", (r == TIME_OK || r == TIME_ERROR || r == TIME_INS || r == TIME_DEL) &&
                  t.tick == 10000 && t.tolerance == 500 << 16 && t.time.tv_sec > 0);
    memset(&t, 0, sizeof t);
    check("clock_adjtime", clock_adjtime(CLOCK_REALTIME, &t) >= 0);
    memset(&t, 0, sizeof t);
    check("monotonic", clock_adjtime(CLOCK_MONOTONIC, &t) == -1 && errno == EOPNOTSUPP);
    check("bad clock", clock_adjtime(1234, &t) == -1 && errno == EINVAL);
    struct timeval old;
    check("adjtime read", adjtime(0, &old) == 0);

    pid_t pid = fork();
    if (pid == 0) {
        if (setuid(1000) != 0)
            _exit(3);
        struct timex u;
        memset(&u, 0, sizeof u);
        u.modes = ADJ_FREQUENCY;
        int ok = adjtimex(&u) == -1 && errno == EPERM;
        memset(&u, 0, sizeof u);
        u.modes = ADJ_OFFSET_SS_READ;
        ok &= adjtimex(&u) >= 0;
        _exit(!ok);
    }
    int st;
    if (getuid() == 0)
        check("plain user", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    else
        waitpid(pid, &st, 0);

    if (argc > 1 && strcmp(argv[1], "set") == 0) {
        /* a step */
        long long s0 = skew();
        memset(&t, 0, sizeof t);
        t.modes = ADJ_SETOFFSET;
        t.time.tv_sec = 100;
        check("setoffset", adjtimex(&t) >= 0);
        long long d = skew() - s0;
        check("stepped", d > 99900000000LL && d < 100100000000LL);
        t.modes = ADJ_SETOFFSET | ADJ_NANO;
        t.time.tv_sec = -100;
        t.time.tv_usec = 0;
        check("step back", adjtimex(&t) >= 0 && llabs(skew() - s0) < 100000000);
        memset(&t, 0, sizeof t);
        t.modes = ADJ_TICK;
        t.tick = 5000;
        check("bad tick", adjtimex(&t) == -1 && errno == EINVAL);

        /* adjtime: 200 us, slewed at 500 ppm, so 0.4 s */
        s0 = skew();
        struct timeval delta = { 0, 200 };
        check("adjtime", adjtime(&delta, &old) == 0);
        usleep(100000);
        check("adjtime left", adjtime(0, &old) == 0 && old.tv_sec == 0 && old.tv_usec > 0 &&
                              old.tv_usec < 200);
        usleep(400000);
        check("adjtime done", adjtime(0, &old) == 0 && old.tv_sec == 0 && old.tv_usec == 0);
        d = skew() - s0;
        check("slewed", d > 150000 && d < 260000);

        /* +500 ppm for a second: 500 us */
        memset(&t, 0, sizeof t);
        t.modes = ADJ_FREQUENCY;
        t.freq = 500 << 16;
        s0 = skew();
        check("frequency", adjtimex(&t) >= 0);
        sleep(1);
        d = skew() - s0;
        t.modes = ADJ_FREQUENCY;
        t.freq = 0;
        adjtimex(&t);
        check("faster", d > 400000 && d < 650000);

        /* the status: synchronized, then not */
        memset(&t, 0, sizeof t);
        t.modes = ADJ_STATUS;
        t.status = STA_PLL;
        r = adjtimex(&t);
        check("synced", r == TIME_OK && (t.status & STA_PLL) && !(t.status & STA_UNSYNC));
        t.modes = ADJ_STATUS | ADJ_MAXERROR;
        t.status = STA_UNSYNC;
        t.maxerror = 1000;
        r = adjtimex(&t);
        check("unsynced", r == TIME_ERROR && (t.status & STA_UNSYNC) && t.maxerror == 1000);
        /* the error grows by 500 us a second, idle ones too */
        sleep(4);
        memset(&t, 0, sizeof t);
        adjtimex(&t);
        if (t.maxerror < 2000 || t.maxerror > 4000)
            printf("timextest: maxerror after 4 s: %ld\n", (long)t.maxerror);
        check("maxerror grows", t.maxerror >= 2000 && t.maxerror <= 4000);
    }
    if (!bad)
        printf("timextest: ok\n");
    return bad;
}

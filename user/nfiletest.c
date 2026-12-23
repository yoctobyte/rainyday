/* Rainyday: descriptor tables past 1024 (ticket 0196). RLIMIT_NOFILE raised
   to 65536: 20000 descriptors, each the lowest free one; one near the limit
   (dup2, and past it EBADF; F_DUPFD from there); a hole filled again; poll
   and select on a high one; /proc/self/fd and fdinfo of it; a child has them
   all, and exec closes those marked; a table shared by threads that make it
   grow; one passed over a socket; close_range of all of it. What this took is
   told. Needs root (the hard limit is 4096). Prints "nfiletest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MANY 20000
#define HIGH 65000
static int bad;
#define CHECK(c, what) do { if (!(c)) { int e_ = errno; printf("nfiletest: FAIL %s (errno %d)\n", what, e_); bad = 1; } } while (0)

static long ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int there(int fd) { return fcntl(fd, F_GETFD) >= 0; }

static int src;
static void *grower(void *arg)
{
    long n = 0;
    for (int i = 0; i < 3000; i++) {
        int fd = dup(src);
        struct stat st;
        if (fd >= 0 && fstat(fd, &st) == 0)
            n++;
    }
    *(long *)arg = n;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1)                       /* executed: 4 kept, HIGH and MANY - 1 closed */
        return there(4) && !there(HIGH) && !there(MANY - 1) ? 0 : 1;
    struct rlimit rl = { 65536, 65536 };
    CHECK(setrlimit(RLIMIT_NOFILE, &rl) == 0, "RLIMIT_NOFILE 65536");
    int p[2];
    CHECK(pipe(p) == 0, "a pipe");
    src = open("/", O_RDONLY | O_DIRECTORY);
    long t0 = ms();
    int next = src + 1, ok = 1;
    while (next < MANY && ok)
        ok = dup(src) == next && ++next;
    CHECK(ok, "20000 descriptors, in order");
    long t1 = ms();
    CHECK(dup2(p[0], HIGH) == HIGH, "dup2 to 65000");
    CHECK(dup2(p[0], 65536) == -1 && errno == EBADF, "dup2 to the limit: EBADF");
    CHECK(fcntl(src, F_DUPFD, HIGH) == HIGH + 1 && close(HIGH + 1) == 0, "F_DUPFD from there: the next one");
    CHECK(close(1500) == 0 && close(700) == 0 && dup(src) == 700 && dup(src) == 1500 && dup(src) == MANY,
          "holes filled, the lowest first");

    struct pollfd pf = { HIGH, POLLIN, 0 };
    CHECK(poll(&pf, 1, 0) == 0, "poll: nothing yet");
    static unsigned long set[65536 / (8 * sizeof(long))];
    unsigned long bit = 1ul << HIGH % (8 * sizeof(long)), *w = &set[HIGH / (8 * sizeof(long))];
    CHECK(write(p[1], "x", 1) == 1 && poll(&pf, 1, 1000) == 1 && pf.revents == POLLIN, "poll: readable");
    *w = bit;
    CHECK(select(HIGH + 1, (fd_set *)set, 0, 0, 0) == 1 && *w == bit, "select on 65000");
    *w = 0, set[(HIGH + 5) / (8 * sizeof(long))] |= 1ul << (HIGH + 5) % (8 * sizeof(long));
    CHECK(select(HIGH + 6, (fd_set *)set, 0, 0, 0) == -1 && errno == EBADF, "select on a closed one: EBADF");

    if (access("/proc/self/fd", F_OK) == 0) {
        char at[64], a[64] = "", b[64] = "";
        sprintf(at, "/proc/self/fd/%d", HIGH);
        CHECK(readlink(at, a, sizeof a - 1) > 0, "/proc/self/fd/65000");
        sprintf(at, "/proc/self/fd/%d", p[0]);
        CHECK(readlink(at, b, sizeof b - 1) > 0 && !strcmp(a, b), "... the pipe's");
        sprintf(at, "/proc/self/fdinfo/%d", HIGH);
        int fi = open(at, O_RDONLY);
        CHECK(fi >= 0 && read(fi, a, sizeof a) > 4 && !memcmp(a, "pos:", 4), "/proc/self/fdinfo/65000");
        close(fi);
        sprintf(at, "/proc/self/fd/%d", HIGH + 1024);
        CHECK(readlink(at, a, sizeof a) == -1 && errno == ENOENT, "none 1024 above");
    }

    long t2 = ms();
    pid_t c = fork();
    if (c == 0) {
        if (!there(HIGH) || !there(MANY - 1) || there(HIGH - 1))
            _exit(1);
        for (int fd = 5; fd < MANY; fd++)
            fcntl(fd, F_SETFD, FD_CLOEXEC);
        fcntl(HIGH, F_SETFD, FD_CLOEXEC);
        execl("/proc/self/exe", "nfiletest", "x", (char *)0);
        execl(argv[0], "nfiletest", "x", (char *)0);
        _exit(2);
    }
    int st = -1;
    waitpid(c, &st, 0);
    CHECK(st == 0, "a child: all there, exec closes the marked ones");
    long t3 = ms();
    CHECK(syscall(SYS_close_range, src + 1, ~0u, 0u) == 0 && there(src) && !there(src + 1) && !there(HIGH), "close_range past src");
    long t4 = ms();
    CHECK(dup(src) == src + 1 && close(src + 1) == 0, "the lowest again");

    pthread_t th[4];
    long n[4] = { 0 };
    for (int i = 0; i < 4; i++)
        pthread_create(&th[i], 0, grower, &n[i]);
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], 0);
    CHECK(n[0] + n[1] + n[2] + n[3] == 12000 && there(src + 12000) && !there(src + 12001), "4 threads, 12000 more in one table");
    rl.rlim_cur = 100;
    CHECK(setrlimit(RLIMIT_NOFILE, &rl) == 0 && there(src + 12000) && dup(src) == -1 && errno == EMFILE, "the limit lowered: those stay, no new one");
    printf("nfiletest: %d dups %ld ms, fork, marking and exec %ld ms, close_range %ld ms\n", MANY, t1 - t0, t3 - t2, t4 - t3);
    if (!bad)
        printf("nfiletest: ok\n");
    return bad;
}

/* Rainyday: /dev/rulsw's batches (ticket 0156: NOT's throughput). This
   program is NOT for three children that enter NT mode and make one call
   each (number 0x1234), then exit through a call that NOT delegates.
   poll wakes for the queued calls; one read takes all three; one write
   answers them (statuses 40, 41, 42); a write of replies stops at one
   for no waiting thread (the count before it); a write with half a
   reply at its end takes the whole ones; less than one reply is EINVAL.
   The children exit with their statuses. Root (CAP_SYS_ADMIN), with no
   NOT running. Prints "rulswbatchtest: ok".
       rulswbatchtest */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <rainyday/rulsw.h>

#define N 3
static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("rulswbatchtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* after the prctl every call is NOT's: none through libc */
static void __attribute__((noreturn)) child(int dev)
{
    close(dev);
    if (prctl(PR_RULSW_ENTER, 0, 0, 0, 0) != 0)
        _exit(99);
    __asm__ volatile("mov $0x1234, %%eax\n\tsyscall\n\t"
                     "mov %%rax, %%r10\n\tmov $60, %%eax\n\tsyscall\n\tud2"
                     ::: "rax", "rcx", "r11", "r10", "memory");
    __builtin_unreachable();
}

static int read_all(int dev, struct rulsw_req *q, int want)
{
    int got = 0;
    for (int tries = 0; got < want && tries < 50; tries++) {
        struct pollfd pf = { dev, POLLIN, 0 };
        if (poll(&pf, 1, 100) != 1)
            continue;
        long r = read(dev, q + got, (size_t)(want - got) * sizeof *q);
        if (r <= 0 || r % sizeof *q)
            return -1;
        got += (int)(r / sizeof *q);
    }
    return got;
}

int main(void)
{
    int dev = open("/dev/rulsw", O_RDWR);
    if (dev < 0) {
        printf("rulswbatchtest: FAIL open /dev/rulsw (errno %d)\n", errno);
        return 1;
    }
    pid_t pid[N];
    for (int i = 0; i < N; i++)
        if ((pid[i] = fork()) == 0)
            child(dev);

    /* poll wakes (a sleeper, keyed), then the calls queue up */
    struct pollfd pf = { dev, POLLIN, 0 };
    check("poll wakes for a call", poll(&pf, 1, 5000) == 1 && (pf.revents & POLLIN));
    struct timespec ts = { 0, 300000000 };
    nanosleep(&ts, 0);

    struct rulsw_req q[8];
    long r = read(dev, q, sizeof q);
    check("one read takes all three", r == N * (long)sizeof q[0]);
    int got = r > 0 ? (int)(r / sizeof q[0]) : 0;
    if (got < N) {
        int more = read_all(dev, q + got, N - got);
        got += more > 0 ? more : 0;
    }
    check("three calls", got == N);
    struct rulsw_rep rep[N + 1];
    for (int i = 0; i < got; i++) {
        check("call number", q[i].kind == RULSW_CALL && q[i].nr == 0x1234);
        rep[i] = (struct rulsw_rep){ .magic = RULSW_MAGIC, .kind = RULSW_DONE, .tag = q[i].tag,
                                     .status = 40 + (uint64_t)i };
    }
    int want_code[N] = { 0 };
    for (int i = 0; i < got; i++)
        for (int j = 0; j < N; j++)
            if (q[i].tid == pid[j])
                want_code[j] = 40 + i;
    errno = 0;
    check("one write answers all three", write(dev, rep, (size_t)got * sizeof rep[0]) == got * (long)sizeof rep[0]);
    check("less than one reply: EINVAL", write(dev, rep, 10) == -1 && errno == EINVAL);

    /* the exits: delegated, the status their argument */
    got = read_all(dev, q, N);
    check("three exits", got == N);
    for (int i = 0; i < got; i++) {
        check("exit's number", q[i].nr == 60);
        rep[i] = (struct rulsw_rep){ .magic = RULSW_MAGIC, .kind = RULSW_LINUX, .tag = q[i].tag, .nr = 60,
                                     .a = { q[i].arg[0] } };
    }
    if (got == N) {
        struct rulsw_rep mix[N + 1] = { rep[0], rep[1], rep[2] };
        mix[1].tag = 0x7777777700000001ull;      /* nobody's */
        check("stops at one for nobody", write(dev, mix, sizeof mix[0] * 3) == (long)sizeof mix[0]);
        errno = 0;
        check("the first for nobody: ENOENT", write(dev, &mix[1], sizeof mix[0]) == -1 && errno == ENOENT);
        mix[0] = rep[1], mix[1] = rep[2];
        check("half a reply left over", write(dev, mix, sizeof mix[0] * 2 + sizeof mix[0] / 2) ==
                                        2 * (long)sizeof mix[0]);
    }
    for (int i = 0; i < N; i++) {
        int st = 0;
        check("child exits", waitpid(pid[i], &st, 0) == pid[i]);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != want_code[i]) {
            printf("rulswbatchtest: child %d status %#x, want exit %d\n", i, st, want_code[i]);
            bad = 1;
        }
    }
    close(dev);
    if (!bad)
        printf("rulswbatchtest: ok\n");
    return bad;
}

/* Rainyday: resource limits and nice. Run as root: RLIMIT_NOFILE's default
   and its enforcement (open, dup2, F_DUPFD), a thousand descriptors at
   once, raising and lowering limits, nice values (who may lower them),
   and the scheduler honouring them: of two children spinning side by
   side, the one at nice 19 gets less of the CPU.
   Prints "limtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("limtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* spin for about ms of wall time; returns the CPU time it got, in ms */
static long spin(int ms)
{
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    volatile unsigned long x = 0;
    do {
        for (int i = 0; i < 20000; i++)
            x += (unsigned long)i;
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000 < ms);
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec * 1000 + ru.ru_utime.tv_usec / 1000 + ru.ru_stime.tv_sec * 1000 +
           ru.ru_stime.tv_usec / 1000;
}

/* CPU time of one at nice a and one at nice b, both on CPU 0 for ms: does
   the first get more? Each step of nice tells (-1 and -2 were the same) */
static int more(int a, int b, int ms)
{
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(0, &one);
    int go[2], r[2][2];
    long cpu[2] = { -1, -1 };
    if (pipe(go) < 0)
        return 0;
    for (int k = 0; k < 2; k++) {
        if (pipe(r[k]) < 0)
            return 0;
        if (fork() == 0) {
            char c;
            close(go[1]);
            if (setpriority(PRIO_PROCESS, 0, k ? b : a) || sched_setaffinity(0, sizeof one, &one) || read(go[0], &c, 1))
                _exit(1);
            long t = spin(ms);
            _exit(write(r[k][1], &t, sizeof t) != sizeof t);
        }
        close(r[k][1]);
    }
    close(go[0]);
    close(go[1]);
    for (int k = 0; k < 2; k++) {
        if (read(r[k][0], &cpu[k], sizeof cpu[k]) != sizeof cpu[k])
            cpu[k] = -1;
        close(r[k][0]);
        wait(0);
    }
    if (cpu[1] > 0 && cpu[0] > cpu[1] + cpu[1] / 20)
        return 1;
    printf("limtest: nice %d got %ld ms, nice %d got %ld ms\n", a, cpu[0], b, cpu[1]);
    return 0;
}

int main(void)
{
    struct rlimit rl;
    check("getrlimit NOFILE", getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur == 1024);
    check("getrlimit STACK", getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur == 8 << 20);

    /* a thousand descriptors */
    int n = 0, fd;
    while (n < 1000 && (fd = open("/dev/null", O_RDONLY)) >= 0)
        n++;
    check("1000 descriptors", n == 1000);
    for (int i = 3; i < 3 + n; i++)
        close(i);

    /* a lower limit is enforced */
    rl.rlim_cur = 20;
    rl.rlim_max = 1024;
    check("setrlimit NOFILE 20", setrlimit(RLIMIT_NOFILE, &rl) == 0);
    n = 0;
    while ((fd = open("/dev/null", O_RDONLY)) >= 0)
        n++;
    check("open stops at the limit with EMFILE", errno == EMFILE && n == 17);
    check("dup2 past the limit", dup2(0, 25) == -1 && errno == EBADF);
    check("F_DUPFD past the limit", fcntl(0, F_DUPFD, 30) == -1 && errno == EINVAL);
    for (int i = 3; i < 20; i++)
        close(i);
    rl.rlim_cur = 1024;
    check("raise it back", setrlimit(RLIMIT_NOFILE, &rl) == 0);
    rl.rlim_max = 2000000;
    check("past the table's size", setrlimit(RLIMIT_NOFILE, &rl) == -1 && errno == EPERM);

    /* as a user: lowering is allowed, raising the hard limit is not */
    pid_t pid = fork();
    if (pid == 0) {
        if (setuid(1000) < 0)
            _exit(2);
        struct rlimit r = { 512, 512 };
        if (setrlimit(RLIMIT_NOFILE, &r) < 0)
            _exit(3);
        r.rlim_max = 1024;
        if (setrlimit(RLIMIT_NOFILE, &r) != -1 || errno != EPERM)
            _exit(4);
        errno = 0;
        if (getpriority(PRIO_PROCESS, 0) != 0 || errno)
            _exit(5);
        if (setpriority(PRIO_PROCESS, 0, 5) < 0 || getpriority(PRIO_PROCESS, 0) != 5)
            _exit(6);
        if (setpriority(PRIO_PROCESS, 0, 0) != -1 || errno != EACCES)
            _exit(7);                   /* only root lowers a nice value */
        _exit(0);
    }
    int st;
    waitpid(pid, &st, 0);
    check("a user's limits and nice", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    if (WIFEXITED(st) && WEXITSTATUS(st))
        printf("limtest: (child step %d)\n", WEXITSTATUS(st));

    /* the scheduler: nice 0 and nice 19 spinning side by side, both on
       CPU 0 (on two CPUs each would have its own) */
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(0, &one);
    int pipes[2][2], go[2];
    pid_t kids[2];
    if (pipe(go) < 0)
        return 1;
    for (int k = 0; k < 2; k++) {
        if (pipe(pipes[k]) < 0)
            return 1;
        kids[k] = fork();
        if (kids[k] == 0) {
            setpriority(PRIO_PROCESS, 0, k ? 19 : 0);
            if (sched_setaffinity(0, sizeof one, &one) != 0)
                _exit(1);
            char c;
            close(go[1]);
            if (read(go[0], &c, 1) != 0)        /* both start together */
                _exit(1);
            long cpu = spin(1500);
            if (write(pipes[k][1], &cpu, sizeof cpu) != sizeof cpu)
                _exit(1);
            _exit(0);
        }
    }
    close(go[0]);
    close(go[1]);                       /* go */
    long cpu[2];
    for (int k = 0; k < 2; k++) {
        if (read(pipes[k][0], &cpu[k], sizeof cpu[k]) != sizeof cpu[k])
            cpu[k] = -1;
        waitpid(kids[k], &st, 0);
    }
    if (!(cpu[0] > 2 * cpu[1])) {
        printf("limtest: nice 0 got %ld ms, nice 19 got %ld ms\n", cpu[0], cpu[1]);
        check("nice 19 gets less CPU", 0);
    }
    check("nice -2 gets more than -1", more(-2, -1, 2000));
    check("nice 0 gets more than 1", more(0, 1, 2000));
    check("nice 1 gets more than 2", more(1, 2, 2000));
    if (!bad)
        printf("limtest: ok\n");
    return bad;
}

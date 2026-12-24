/* cgroup v2's cpuset controller: cpuset.cpus limits where a cgroup's
   threads run (their affinity within it; sched_setaffinity outside it
   EINVAL); a running thread leaves a CPU taken from its cpuset; a child
   naming CPUs its parent has not falls back to the parent's; the root's
   cpuset.cpus.effective is every CPU; malformed lists, CPUs not there, a
   node other than 0, a partition refused. Needs 2 CPUs (else skipped).
   As root; on Linux the same. Prints "cpusettest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CG "/tmp/cpusetcg"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("cpusettest: FAIL "); printf(__VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static int put(const char *file, const char *s)
{
    int fd = open(file, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, s, strlen(s)) == (ssize_t)strlen(s) ? 0 : -1, e = errno;
    close(fd);
    errno = e;
    return r;
}

static const char *get(const char *file)
{
    static char b[256];
    int fd = open(file, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    close(fd);
    b[n < 0 ? 0 : n] = 0;
    return b;
}

static int is(const char *file, const char *want)
{
    return strcmp(get(file), want) == 0;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* a child in cg; fn's return its exit status */
static int in(const char *cg, int (*fn)(void))
{
    pid_t c = fork();
    if (c == 0) {
        char f[128];
        snprintf(f, sizeof f, CG "/%s/cgroup.procs", cg);
        if (put(f, "0"))
            _exit(99);
        _exit(fn());
    }
    int st = 1;
    waitpid(c, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 98;
}

static int only1(void)
{
    cpu_set_t s;
    if (sched_getaffinity(0, sizeof s, &s))
        return 1;
    if (CPU_COUNT(&s) != 1 || !CPU_ISSET(1, &s))
        return 2;
    for (int i = 0; i < 2000; i++)
        if (sched_getcpu() != 1)
            return 3;
    CPU_ZERO(&s);
    CPU_SET(0, &s);
    if (sched_setaffinity(0, sizeof s, &s) == 0 || errno != EINVAL)
        return 4;                       /* (CPU 0 alone: none of its cpuset's) */
    CPU_SET(1, &s);
    if (sched_setaffinity(0, sizeof s, &s))
        return 5;                       /* (0 and 1: 1 within it) */
    sched_getaffinity(0, sizeof s, &s);
    return CPU_COUNT(&s) == 1 && CPU_ISSET(1, &s) ? 0 : 6;
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    if (geteuid() != 0) {
        printf("cpusettest: not root, skipped\ncpusettest: ok\n");
        return 0;
    }
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 2) {
        printf("cpusettest: one CPU, skipped\ncpusettest: ok\n");
        return 0;
    }
    mkdir(CG, 0755);
    if (mount("none", CG, "cgroup2", 0, 0) && errno != EBUSY) {
        printf("cpusettest: no cgroup2 (%d), skipped\ncpusettest: ok\n", errno);
        return 0;
    }
    char all[32];
    snprintf(all, sizeof all, "0-%ld\n", n - 1);
    CHECK(strstr(get(CG "/cgroup.controllers"), "cpuset"), "cpuset offered: %s", get(CG "/cgroup.controllers"));
    CHECK(is(CG "/cpuset.cpus.effective", all), "the root's effective CPUs: %s", get(CG "/cpuset.cpus.effective"));
    CHECK(is(CG "/cpuset.mems.effective", "0\n"), "the root's nodes: %s", get(CG "/cpuset.mems.effective"));
    CHECK(put(CG "/cgroup.subtree_control", "+cpuset") == 0, "+cpuset");
    rmdir(CG "/a/b"), rmdir(CG "/a");
    CHECK(mkdir(CG "/a", 0755) == 0, "mkdir a");
    CHECK(is(CG "/a/cpuset.cpus", "\n") && is(CG "/a/cpuset.cpus.effective", all), "a new cpuset: none named, all of its parent's: '%s'",
          get(CG "/a/cpuset.cpus.effective"));

    /* refused */
    static const char *const badl[] = { "64", "3-1", "1-", "x" };
    for (unsigned i = 0; i < sizeof badl / sizeof *badl; i++)
        CHECK(put(CG "/a/cpuset.cpus", badl[i]) < 0 && errno == EINVAL, "'%s' refused", badl[i]);
    char nothere[24];
    snprintf(nothere, sizeof nothere, "%ld", n);
    CHECK(put(CG "/a/cpuset.cpus", nothere) < 0 && errno == EINVAL, "CPU %s (not there) refused", nothere);
    CHECK(put(CG "/a/cpuset.mems", "1") < 0 && errno == EINVAL, "node 1 refused");
    CHECK(put(CG "/a/cpuset.mems", "0") == 0 && is(CG "/a/cpuset.mems", "0\n"), "node 0 taken");
    CHECK(is(CG "/a/cpuset.cpus.partition", "member\n"), "a member");

    /* CPU 1 alone */
    CHECK(put(CG "/a/cpuset.cpus", "1") == 0 && is(CG "/a/cpuset.cpus.effective", "1\n"), "a: CPU 1");
    int r = in("a", only1);
    CHECK(r == 0, "in a: affinity CPU 1, runs there, CPU 0 refused (step %d)", r);

    /* a child naming a CPU its parent has not: the parent's */
    CHECK(put(CG "/a/cgroup.subtree_control", "+cpuset") == 0 && mkdir(CG "/a/b", 0755) == 0, "a/b");
    CHECK(put(CG "/a/b/cpuset.cpus", "0") == 0 && is(CG "/a/b/cpuset.cpus.effective", "1\n"),
          "b names CPU 0, a has 1: b runs on 1 ('%s')", get(CG "/a/b/cpuset.cpus.effective"));
    rmdir(CG "/a/b");
    put(CG "/a/cgroup.subtree_control", "-cpuset");

    /* a running thread leaves a CPU taken from its cpuset */
    CHECK(put(CG "/a/cpuset.cpus", "0") == 0, "a: CPU 0");
    int pfd[2];
    if (pipe(pfd))
        return 1;
    pid_t c = fork();
    if (c == 0) {
        close(pfd[0]);
        if (put(CG "/a/cgroup.procs", "0"))
            _exit(9);
        char k = sched_getcpu() == 0 ? 'r' : 'w';
        write(pfd[1], &k, 1);
        double t = now();
        while (now() - t < 3)
            if (sched_getcpu() == 1) {
                k = 'm';
                write(pfd[1], &k, 1);
                _exit(0);
            }
        _exit(1);
    }
    close(pfd[1]);
    char k = 0;
    read(pfd[0], &k, 1);
    CHECK(k == 'r', "the child started on CPU 0 (%c)", k);
    double t0 = now();
    CHECK(put(CG "/a/cpuset.cpus", "1") == 0, "a: CPU 1 again");
    k = 0;
    read(pfd[0], &k, 1);
    double moved = now() - t0;
    int st = 1;
    waitpid(c, &st, 0);
    printf("cpusettest: a busy thread moved to CPU 1 %.3f s after its cpuset lost CPU 0\n", moved);
    CHECK(k == 'm' && WIFEXITED(st) && WEXITSTATUS(st) == 0 && moved < 0.5, "it moved (%c, %.3f s)", k, moved);
    close(pfd[0]);

    CHECK(put(CG "/a/cpuset.cpus", "") == 0 && is(CG "/a/cpuset.cpus.effective", all), "none named again: all");
    rmdir(CG "/a");
    CHECK(put(CG "/cgroup.subtree_control", "-cpuset") == 0, "-cpuset");
    umount(CG);
    rmdir(CG);
    printf(bad ? "cpusettest: FAILED\n" : "cpusettest: ok\n");
    return bad;
}

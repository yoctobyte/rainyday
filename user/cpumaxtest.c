/* Rainyday: cgroup v2's cpu.max: a cgroup's CPU time in each period. What
   may be written to it; a busy process under 50000 100000 gets half a
   CPU, two together the same half; a parent's limit holds for a child that
   has a larger one or none; processes too short to see a tick are counted;
   a held process can be killed, and runs on when the limit goes or it is
   moved out; cpu.stat counts periods and waits. As root; the same on
   Linux. Prints "cpumaxtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CG "/tmp/cpumax"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("cpumaxtest: FAIL "); printf(__VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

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
    static char b[1024];
    int fd = open(file, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    close(fd);
    b[n < 0 ? 0 : n] = 0;
    return b;
}

static long stat_of(const char *file, const char *key)
{
    const char *p = strstr(get(file), key);
    return p ? atol(p + strlen(key)) : -1;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void nap(double s)
{
    struct timespec t = { (time_t)s, (long)((s - (double)(time_t)s) * 1e9) };
    nanosleep(&t, 0);
}

/* a busy process in cg (with forks: one that runs short ones, one after another) */
static pid_t busy(const char *cg, int forks)
{
    char f[128], v[16];
    int go[2];
    if (pipe(go))
        exit(1);
    pid_t p = fork();
    if (p == 0) {
        char c;
        close(go[1]);
        if (read(go[0], &c, 1) != 1)
            _exit(1);
        for (;;)
            if (forks) {
                pid_t q = fork();
                if (q == 0) {
                    for (double t = now(); now() - t < 0.002;) ;
                    _exit(0);
                }
                waitpid(q, 0, 0);
            }
    }
    snprintf(f, sizeof f, "%s/cgroup.procs", cg);
    snprintf(v, sizeof v, "%d", p);
    CHECK(put(f, v) == 0, "into %s", cg);
    if (write(go[1], "x", 1) != 1)
        exit(1);
    close(go[0]);
    close(go[1]);
    return p;
}

static void end(pid_t p)
{
    int st = 0;
    double t = now();
    kill(p, SIGKILL);
    CHECK(waitpid(p, &st, 0) == p && WIFSIGNALED(st), "killed");
    CHECK(now() - t < 1, "killed at once (%.2f s)", now() - t);
}

/* what a virtual machine's host took of CPU cpu (-1: of all) since the start, in seconds */
static double stolen(int cpu)
{
    char l[256], name[16];
    double v = 0;
    snprintf(name, sizeof name, cpu < 0 ? "cpu " : "cpu%d ", cpu);
    FILE *f = fopen("/proc/stat", "r");
    while (f && fgets(l, sizeof l, f)) {
        unsigned long long x;
        if (!strncmp(l, name, strlen(name)) && sscanf(l + strlen(name), "%*u %*u %*u %*u %*u %*u %*u %llu", &x) == 1)
            v = (double)x / (double)sysconf(_SC_CLK_TCK);
    }
    if (f)
        fclose(f);
    return v;
}

static double lost;                     /* taken by the host meanwhile, of one CPU: it may be missing from a share */
/* the share of one CPU that cg used in the next s seconds */
static double share(const char *cg, double s)
{
    char f[128];
    snprintf(f, sizeof f, "%s/cpu.stat", cg);
    double t = now(), st = stolen(-1);
    long u = stat_of(f, "usage_usec ");
    nap(s);
    long d = stat_of(f, "usage_usec ") - u;
    t = now() - t;
    lost = (stolen(-1) - st) / t;
    return (double)d / 1e6 / t;
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    mkdir(CG, 0755);
    if (mount("none", CG, "cgroup2", 0, 0)) {
        printf("cpumaxtest: FAIL mount (errno %d)\n", errno);
        return 1;
    }
    CHECK(strstr(get(CG "/cgroup.controllers"), "cpu"), "cpu listed");
    CHECK(put(CG "/cgroup.subtree_control", "+cpu") == 0, "+cpu");
    mkdir(CG "/a", 0755);
    CHECK(put(CG "/a/cgroup.subtree_control", "+cpu") == 0, "+cpu in a");
    mkdir(CG "/a/b", 0755);
    CHECK(!strcmp(get(CG "/a/cpu.max"), "max 100000\n"), "no limit at first: %s", get(CG "/a/cpu.max"));
    static const struct { const char *w, *r; } ok[] = {
        { "50000 100000", "50000 100000\n" }, { "20000", "20000 100000\n" }, { "max 50000", "max 50000\n" },
        { "250000 100000\n", "250000 100000\n" }, { "max", "max 100000\n" } };
    for (unsigned i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        CHECK(put(CG "/a/cpu.max", ok[i].w) == 0, "write %s", ok[i].w);
        CHECK(!strcmp(get(CG "/a/cpu.max"), ok[i].r), "after %s: %s", ok[i].w, get(CG "/a/cpu.max"));
    }
    static const char *no[] = { "x", "500 100000", "50000 100", "50000 2000000", "-1", "maxi" };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++)
        CHECK(put(CG "/a/cpu.max", no[i]) == -1 && errno == EINVAL, "%s refused", no[i]);

    CHECK(put(CG "/a/cpu.max", "50000 100000") == 0, "half");
    double st0 = stolen(-1);
    pid_t p = busy(CG "/a/b", 0);
    nap(0.2);
    double s = share(CG "/a", 2);
    CHECK(s + lost > 0.42 && s < 0.58, "one busy, half a CPU: %.2f", s);
    CHECK(stat_of(CG "/a/cpu.stat", "nr_periods ") >= 15, "nr_periods %ld", stat_of(CG "/a/cpu.stat", "nr_periods "));
    /* (a period the host took half of is not throttled) */
    CHECK((double)stat_of(CG "/a/cpu.stat", "nr_throttled ") + (stolen(-1) - st0) / 0.05 >= 15, "nr_throttled %ld", stat_of(CG "/a/cpu.stat", "nr_throttled "));
    CHECK((double)stat_of(CG "/a/cpu.stat", "throttled_usec ") + (stolen(-1) - st0) * 1e6 > 600000, "throttled_usec %ld", stat_of(CG "/a/cpu.stat", "throttled_usec "));
    CHECK(put(CG "/a/b/cpu.max", "90000 100000") == 0, "more below");
    pid_t q = busy(CG "/a/b", 0);
    nap(0.2);
    s = share(CG "/a", 2);
    CHECK(s + lost > 0.42 && s < 0.58, "two busy, the parent's half: %.2f", s);
    end(q);
    CHECK(put(CG "/a/b/cpu.max", "20000 100000") == 0, "less below");
    nap(0.2);
    s = share(CG "/a/b", 2);
    CHECK(s + lost > 0.14 && s < 0.26, "a fifth below: %.2f", s);

    /* held for long: killed at once; and let go when the limit goes, or by a move */
    CHECK(put(CG "/a/b/cpu.max", "1000 1000000") == 0, "a thousandth");
    nap(0.3);
    q = busy(CG "/a/b", 0);
    nap(0.3);
    end(q);
    CHECK(put(CG "/a/b/cpu.max", "max") == 0 && put(CG "/a/cpu.max", "max") == 0, "no limits");
    s = share(CG "/a/b", 0.5);
    CHECK(s + lost > 0.7, "runs on without: %.2f", s);
    CHECK(put(CG "/a/b/cpu.max", "1000 1000000") == 0, "again");
    nap(0.3);
    char v[16];
    snprintf(v, sizeof v, "%d", p);
    CHECK(put(CG "/cgroup.procs", v) == 0, "moved out");
    struct timespec c0, c1;
    clockid_t cl;
    CHECK(clock_getcpuclockid(p, &cl) == 0 && clock_gettime(cl, &c0) == 0, "its clock");
    lost = stolen(-1);
    nap(0.5);
    clock_gettime(cl, &c1);
    lost = (stolen(-1) - lost) / 0.5;
    s = ((double)(c1.tv_sec - c0.tv_sec) + (double)(c1.tv_nsec - c0.tv_nsec) / 1e9) / 0.5;
    CHECK(s + lost > 0.7, "runs on outside: %.2f", s);
    end(p);

    CHECK(put(CG "/a/b/cpu.max", "30000 100000") == 0, "30%%");
    p = busy(CG "/a/b", 1);
    nap(0.2);
    s = share(CG "/a/b", 2);
    CHECK(s + lost > 0.2 && s < 0.4, "short processes counted: %.2f", s);
    CHECK(put(CG "/a/b/cgroup.kill", "1") == 0, "cgroup.kill");
    waitpid(p, 0, 0);
    nap(0.1);

    /* cpu.max.burst: what idle periods left, up to the burst, spent past the quota */
    CHECK(!strcmp(get(CG "/a/b/cpu.max.burst"), "0\n"), "no burst at first: %s", get(CG "/a/b/cpu.max.burst"));
    CHECK(put(CG "/a/b/cpu.max", "20000 100000") == 0, "20%%");
    CHECK(put(CG "/a/b/cpu.max.burst", "30000") == -1 && errno == EINVAL, "a burst past the quota refused");
    CHECK(put(CG "/a/b/cpu.max.burst", "20000") == 0 && !strcmp(get(CG "/a/b/cpu.max.burst"), "20000\n"), "burst 20000");
    CHECK(put(CG "/a/b/cpu.max", "10000 100000") == -1 && errno == EINVAL, "a quota under the burst refused");
    long b0 = stat_of(CG "/a/b/cpu.stat", "nr_bursts ");
    nap(0.5);                           /* (idle: the bank fills) */
    p = busy(CG "/a/b", 0);
    s = share(CG "/a/b", 1);
    long nb = stat_of(CG "/a/b/cpu.stat", "nr_bursts ") - b0, bu = stat_of(CG "/a/b/cpu.stat", "burst_usec ");
    printf("cpumaxtest: 20%% with a burst of 20 ms: %.2f, %ld bursts, %ld us\n", s, nb, bu);
    CHECK((nb >= 1 || lost > 0.06) && (double)bu + lost * 1e6 >= 5000 && (double)bu <= 25000 + lost * 1e6, "the bank drawn on once idle: %ld bursts, %ld us", nb, bu);
    CHECK(s + lost > 0.15 && s < 0.32, "no more than quota and bank: %.2f", s);
    end(p);

    CHECK(put(CG "/a/cgroup.subtree_control", "-cpu") == 0, "-cpu");
    CHECK(access(CG "/a/b/cpu.max", F_OK) == -1, "cpu.max gone");
    CHECK(rmdir(CG "/a/b") == 0 && rmdir(CG "/a") == 0, "rmdir");
    put(CG "/cgroup.subtree_control", "-cpu");
    umount(CG);
    rmdir(CG);
    if (!bad)
        printf("cpumaxtest: ok\n");
    return bad;
}

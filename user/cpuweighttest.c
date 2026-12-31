/* Rainyday: cgroup v2's cpu.weight and cpu.weight.nice. What may be
   written to them; two busy cgroups on one CPU share it by weight (100
   against 300: a quarter and three quarters), the same at equal weights;
   one alone gets the whole CPU whatever its weight; on two CPUs, one busy
   process in each cgroup gets a CPU of its own (weights share only what
   is short); a cgroup with cpu.idle gets only what is left. As root; the same on Linux. Prints "cpuweighttest: ok". */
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

#define CG "/tmp/cpuweight"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("cpuweighttest: FAIL "); printf(__VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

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

static long usage(const char *cg)
{
    char f[128];
    snprintf(f, sizeof f, "%s/cpu.stat", cg);
    const char *p = strstr(get(f), "usage_usec ");
    return p ? atol(p + 11) : -1;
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

/* a busy process in cg, on CPU cpu (-1: any) */
static pid_t busy(const char *cg, int cpu)
{
    char f[128], v[16];
    int go[2];
    if (pipe(go))
        exit(1);
    pid_t p = fork();
    if (p == 0) {
        char c;
        close(go[1]);
        if (cpu >= 0) {
            cpu_set_t s;
            CPU_ZERO(&s);
            CPU_SET(cpu, &s);
            if (sched_setaffinity(0, sizeof s, &s))
                _exit(1);
        }
        if (read(go[0], &c, 1) != 1)
            _exit(1);
        for (;;)
            ;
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
    kill(p, SIGKILL);
    waitpid(p, 0, 0);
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

/* a CPU's steal is only told when it runs again: at the ends of the time
   looked at, up to a turn of the host's is missing on a crowded one */
static double edge;
static int bcpu;                        /* b's CPU (a's is 0) */
/* the shares that a and b used of what there was of their CPUs in the next s seconds */
static void shares(double s, double *a, double *b)
{
    nap(0.3);                           /* (settled) */
    double t = now(), sa = stolen(0), sb = stolen(bcpu);
    long ua = usage(CG "/a"), ub = usage(CG "/b");
    nap(s);
    double d = now() - t;
    edge = stolen(0) - sa > d / 10 || stolen(bcpu) - sb > d / 10 ? 0.15 : 0;
    *a = (double)(usage(CG "/a") - ua) / 1e6 / (d - (stolen(0) - sa));
    *b = (double)(usage(CG "/b") - ub) / 1e6 / (d - (stolen(bcpu) - sb));
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    mkdir(CG, 0755);
    if (mount("none", CG, "cgroup2", 0, 0)) {
        printf("cpuweighttest: FAIL mount (errno %d)\n", errno);
        return 1;
    }
    CHECK(put(CG "/cgroup.subtree_control", "+cpu") == 0, "+cpu");
    mkdir(CG "/a", 0755);
    mkdir(CG "/b", 0755);
    CHECK(!strcmp(get(CG "/a/cpu.weight"), "100\n"), "100 at first: %s", get(CG "/a/cpu.weight"));
    CHECK(!strcmp(get(CG "/a/cpu.weight.nice"), "0\n"), "nice 0 at first: %s", get(CG "/a/cpu.weight.nice"));
    static const struct { const char *f, *w, *r; } ok[] = {
        { "weight", "1", "1\n" }, { "weight", "10000", "10000\n" }, { "weight", "250\n", "250\n" },
        { "weight.nice", "-20", "8668\n" }, { "weight.nice", "19", "1\n" }, { "weight.nice", "5", "33\n" },
        { "weight", "100", "100\n" } };
    for (unsigned i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        char f[64];
        snprintf(f, sizeof f, CG "/a/cpu.%s", ok[i].f);
        CHECK(put(f, ok[i].w) == 0, "cpu.%s %s", ok[i].f, ok[i].w);
        CHECK(!strcmp(get(CG "/a/cpu.weight"), ok[i].r), "after cpu.%s %s: %s", ok[i].f, ok[i].w, get(CG "/a/cpu.weight"));
    }
    put(CG "/a/cpu.weight", "8668");
    CHECK(!strcmp(get(CG "/a/cpu.weight.nice"), "-20\n"), "8668 is nice -20: %s", get(CG "/a/cpu.weight.nice"));
    put(CG "/a/cpu.weight", "100");
    static const struct { const char *f, *w; int e; } no[] = {
        { "weight", "0", ERANGE }, { "weight", "10001", ERANGE }, { "weight", "x", EINVAL },
        { "weight.nice", "-21", ERANGE }, { "weight.nice", "20", ERANGE } };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        char f[64];
        snprintf(f, sizeof f, CG "/a/cpu.%s", no[i].f);
        CHECK(put(f, no[i].w) == -1 && errno == no[i].e, "cpu.%s %s refused", no[i].f, no[i].w);
    }

    double a, b;
    pid_t pa = busy(CG "/a", 0), pb = busy(CG "/b", 0);
    shares(2, &a, &b);
    printf("cpuweighttest: 100/100 on one CPU: %.2f %.2f\n", a, b);
    CHECK(a > 0.35 && b > 0.35 && a + b > 0.9 - edge, "equal weights share evenly: %.2f %.2f", a, b);
    CHECK(put(CG "/b/cpu.weight", "300") == 0, "b 300");
    shares(3, &a, &b);
    printf("cpuweighttest: 100/300 on one CPU: %.2f %.2f\n", a, b);
    CHECK(a + b > 0.9 - edge && b / (a + 0.001) > 2.2 && b / (a + 0.001) < 4.2, "by weight, 1 to 3: %.2f %.2f", a, b);
    CHECK(put(CG "/a/cpu.weight", "900") == 0, "a 900");
    shares(3, &a, &b);
    printf("cpuweighttest: 900/300 on one CPU: %.2f %.2f\n", a, b);
    CHECK(a + b > 0.9 - edge && a / (b + 0.001) > 2.2 && a / (b + 0.001) < 4.2, "turned round, 3 to 1: %.2f %.2f", a, b);
    CHECK(!strcmp(get(CG "/b/cpu.idle"), "0\n"), "cpu.idle 0 at first: %s", get(CG "/b/cpu.idle"));
    CHECK(put(CG "/b/cpu.idle", "2") == -1 && errno == EINVAL, "cpu.idle 2 refused");
    CHECK(put(CG "/a/cpu.weight", "100") == 0 && put(CG "/b/cpu.idle", "1") == 0, "b idle");
    shares(3, &a, &b);
    printf("cpuweighttest: 100 against idle (weight 300) on one CPU: %.2f %.2f\n", a, b);
    /* what matters is b: a busy host takes a few per cent from a too, below edge's 10 % (0.90 seen, 12-31) */
    CHECK(a > 0.85 - edge && b < 0.06, "an idle cgroup gets what is left: %.2f %.2f", a, b);
    end(pa);
    shares(1, &a, &b);
    CHECK(b > 0.9 - edge, "idle and alone, the whole CPU: %.2f", b);
    put(CG "/b/cpu.idle", "0");
    put(CG "/a/cpu.weight", "1");
    pa = busy(CG "/a", 0);
    end(pb);
    shares(1, &a, &b);
    CHECK(a > 0.9 - edge, "alone at weight 1, the whole CPU: %.2f", a);
    end(pa);
    if (sysconf(_SC_NPROCESSORS_ONLN) >= 2) {
        pa = busy(CG "/a", 0);
        pb = busy(CG "/b", 1);
        bcpu = 1;
        shares(2, &a, &b);
        printf("cpuweighttest: 1/300 on two CPUs: %.2f %.2f\n", a, b);
        CHECK(a > 0.9 - edge && b > 0.9 - edge, "a CPU each, weights aside: %.2f %.2f", a, b);
        end(pa);
        end(pb);
    }
    rmdir(CG "/a");
    rmdir(CG "/b");
    CHECK(put(CG "/cgroup.subtree_control", "-cpu") == 0, "-cpu");
    umount(CG);
    rmdir(CG);
    printf(bad ? "cpuweighttest: FAILED\n" : "cpuweighttest: ok\n");
    return bad;
}

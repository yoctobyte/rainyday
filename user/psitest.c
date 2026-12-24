/* Rainyday: pressure stall information (ticket 0211). /proc/pressure's
   three files in Linux's format; three busy processes on one CPU make the
   machine's cpu "some" grow by most of the time; a cgroup's one busy
   process sharing its CPU with one outside has its cpu.pressure "some"
   and "full" grow by about half; one held at a memory.high makes its
   memory.pressure grow; the load average climbs with busy processes;
   triggers refused (EOPNOTSUPP). As root; on Linux the same (where PSI is
   on). Prints "psitest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CG "/tmp/psicg"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { int e_ = errno; printf("psitest: FAIL "); printf(__VA_ARGS__); printf(" (errno %d)\n", e_); bad = 1; } } while (0)

static const char *get(const char *file)
{
    static char b[1024];
    int fd = open(file, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    if (fd >= 0)
        close(fd);
    b[n < 0 ? 0 : n] = 0;
    return b;
}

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

/* a line's total= (us) and avg10= (x 100), "some" or "full"; -1: none */
static long long total(const char *file, const char *which, long *avg10)
{
    const char *b = get(file), *l = strstr(b, which);
    unsigned a1 = 0, a2 = 0, x, y, z, w;
    unsigned long long t;
    if (!l || sscanf(l + strlen(which), " avg10=%u.%u avg60=%u.%u avg300=%u.%u total=%llu", &a1, &a2, &x, &y, &z, &w, &t) != 7)
        return -1;
    if (avg10)
        *avg10 = (long)(a1 * 100 + a2);
    return (long long)t;
}

static void nap(double s)
{
    struct timespec t = { (time_t)s, (long)((s - (double)(time_t)s) * 1e9) };
    nanosleep(&t, 0);
}

static pid_t busy(int cpu, const char *cg)
{
    pid_t p = fork();
    if (p == 0) {
        if (cg) {
            char f[128];
            snprintf(f, sizeof f, "%s/cgroup.procs", cg);
            if (put(f, "0"))
                _exit(1);
        }
        cpu_set_t s;
        CPU_ZERO(&s);
        CPU_SET(cpu, &s);
        sched_setaffinity(0, sizeof s, &s);
        for (;;)
            ;
    }
    return p;
}

static void end(pid_t p)
{
    kill(p, SIGKILL);
    waitpid(p, 0, 0);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    static const char *res[] = { "cpu", "memory", "io" };
    for (int i = 0; i < 3; i++) {
        char f[64];
        snprintf(f, sizeof f, "/proc/pressure/%s", res[i]);
        CHECK(total(f, "some", 0) >= 0 && total(f, "full", 0) >= 0, "%s's format: %s", f, get(f));
    }

    /* the machine's CPU: three busy on CPU 0, two of them waiting */
    long long c0 = total("/proc/pressure/cpu", "some", 0);
    pid_t b[3];
    for (int i = 0; i < 3; i++)
        b[i] = busy(0, 0);
    nap(3);
    long a10;
    long long c1 = total("/proc/pressure/cpu", "some", &a10);
    printf("psitest: three on one CPU: cpu some +%lld us in 3 s, avg10 %ld.%02ld\n", c1 - c0, a10 / 100, a10 % 100);
    CHECK(c1 - c0 > 2000000, "cpu some grew by most of 3 s: %lld us", c1 - c0);
    CHECK(a10 > 1000, "avg10 above 10%% (one 2 s step of a full stall: 18%%): %ld", a10);
    nap(3);                             /* (5 s of them: one sample of the load average) */
    double l1 = atof(get("/proc/loadavg"));
    printf("psitest: load average %s", get("/proc/loadavg"));
    CHECK(l1 > 0.1, "the load average climbed: %.2f", l1);
    for (int i = 0; i < 3; i++)
        end(b[i]);

    mkdir(CG, 0755);
    if (mount("none", CG, "cgroup2", 0, 0)) {
        printf("psitest: FAIL cgroup2 (errno %d)\n", errno);
        return 1;
    }
    CHECK(total(CG "/cpu.pressure", "some", 0) >= 0, "the root's cpu.pressure: %s", get(CG "/cpu.pressure"));
    mkdir(CG "/g", 0755);
    CHECK(total(CG "/g/cpu.pressure", "some", 0) == 0 && total(CG "/g/memory.pressure", "full", 0) == 0 &&
          total(CG "/g/io.pressure", "some", 0) == 0, "a new cgroup's: nothing yet");
    CHECK(put(CG "/g/memory.pressure", "some 150000 1000000") == -1 && errno == EOPNOTSUPP, "a trigger refused");

    /* a cgroup's one busy process, its CPU shared with one outside */
    pid_t in = busy(0, CG "/g"), out = busy(0, 0);
    nap(3);
    long long s = total(CG "/g/cpu.pressure", "some", 0), f = total(CG "/g/cpu.pressure", "full", 0);
    printf("psitest: shared CPU: g's cpu some %lld us, full %lld us in 3 s\n", s, f);
    CHECK(s > 800000 && s < 2600000 && f > 800000 && f <= s, "about half, some and full: %lld %lld", s, f);
    end(in);
    end(out);

    /* memory.high: a process over it held */
    CHECK(put(CG "/cgroup.subtree_control", "+memory") == 0, "+memory");
    mkdir(CG "/m", 0755);
    if (put(CG "/m/memory.high", "1M") == 0) {
        pid_t c = fork();
        if (c == 0) {
            if (put(CG "/m/cgroup.procs", "0"))
                _exit(1);
            char *p = mmap(0, 1280 << 10, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            for (int i = 0; i < 1280 << 10; i += 4096)
                p[i] = 1;
            _exit(0);
        }
        int st;
        waitpid(c, &st, 0);
        long long m = total(CG "/m/memory.pressure", "some", 0);
        printf("psitest: 256 KiB over a memory.high of 1M: memory some %lld us, high events in %s", m,
               strstr(get(CG "/m/memory.events"), "high"));
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the held process finished");
        CHECK(m > 300000, "memory some grew: %lld us", m);
        CHECK(total("/proc/pressure/memory", "some", 0) >= m, "the machine's too");
    } else {
        printf("psitest: FAIL memory.high (errno %d)\n", errno);
        bad = 1;
    }
    rmdir(CG "/m");
    rmdir(CG "/g");
    put(CG "/cgroup.subtree_control", "-memory");
    umount(CG);
    rmdir(CG);
    printf(bad ? "psitest: FAILED\n" : "psitest: ok\n");
    return bad;
}

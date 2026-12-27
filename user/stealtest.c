/* Rainyday: the time a virtual machine's host takes away is nobody's CPU
   time (ticket 0223). For three seconds every CPU is busy with two
   processes: user, system, idle and stolen time in /proc/stat add up to
   the time that passed; the processes have used what it calls user and
   system, no more; a process's CPU clock never goes back. How much is
   stolen is the host's affair (none on a real machine): told, not judged.
   "stealtest: ok". The same on Linux. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("stealtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static double now(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* /proc/stat's first line, in seconds: busy, idle, stolen */
static void stat_of(double v[3])
{
    unsigned long long x[8] = { 0 };
    FILE *f = fopen("/proc/stat", "r");
    int n = f ? fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", x, x + 1, x + 2, x + 3, x + 4, x + 5, x + 6, x + 7) : 0;
    check("/proc/stat", n == 8);
    if (f)
        fclose(f);
    double hz = (double)sysconf(_SC_CLK_TCK);
    v[0] = (double)(x[0] + x[1] + x[2] + x[5] + x[6]) / hz;
    v[1] = (double)(x[3] + x[4]) / hz;
    v[2] = (double)x[7] / hz;
}

static void burn(double until, int calls)
{
    volatile uint64_t n = 0;
    double last = 0;
    while (now(CLOCK_MONOTONIC) < until) {
        for (int i = 0; i < 20000; i++)
            n = n + 1;
        for (int i = 0; i < (calls ? 200 : 1); i++) {
            double c = now(CLOCK_PROCESS_CPUTIME_ID);
            if (c < last) {
                printf("stealtest: (%.6f after %.6f)\n", c, last);
                _exit(1);
            }
            last = c;
        }
    }
    _exit(0);
}

static double tv(struct timeval t) { return (double)t.tv_sec + (double)t.tv_usec / 1e6; }

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int cpus = (int)sysconf(_SC_NPROCESSORS_ONLN), st, back = 0;
    double a[3], b[3], t0 = now(CLOCK_MONOTONIC);
    stat_of(a);
    for (int i = 0; i < 2 * cpus; i++)
        if (fork() == 0)
            burn(t0 + 3, i & 1);
    while (wait(&st) > 0)
        back += st != 0;
    stat_of(b);
    double wall = (now(CLOCK_MONOTONIC) - t0) * cpus;
    struct rusage r;
    getrusage(RUSAGE_CHILDREN, &r);
    double busy = b[0] - a[0], idle = b[1] - a[1], took = b[2] - a[2], used = tv(r.ru_utime) + tv(r.ru_stime);
    printf("stealtest: (%d CPUs, %.2f CPU seconds passed: %.2f busy, %.2f idle, %.2f stolen; the processes used %.2f)\n", cpus,
           wall, busy, idle, took, used);
    check("a process's CPU clock goes back", back == 0);
    check("busy, idle and stolen are all of the time", busy + idle + took > 0.9 * wall && busy + idle + took < 1.1 * wall);
    check("the processes used what was busy", used > 0.85 * busy && used < 1.05 * busy + 0.1);
    printf("stealtest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

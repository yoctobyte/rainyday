/* Rainyday: the kernel's share of an NT call's round trip (ticket 0157).
   This program is a NOT that does nothing: a child enters NT mode and
   makes COUNT null calls; the server answers each with RULSW_DONE at
   once. Microseconds per call, for three ways of serving:
     poll   poll, read one, write one (NOT's loop of 12-17)
     read   a blocking read, write one
     batch  a blocking read of up to 16, one write of their replies
   /proc/kprof's report for the poll way is printed after it, between
   KPROF-BEGIN and KPROF-END (tools/kprof.sh reads it). First the plain
   costs to compare (baselines()). Root, no NOT.
       rulswbench [COUNT] (default 100000) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <rainyday/rulsw.h>

static void __attribute__((noreturn)) child(int dev, long count)
{
    close(dev);
    if (prctl(PR_RULSW_ENTER, 0, 0, 0, 0) != 0)
        _exit(99);
    /* count calls of 0x1234, then exit (delegated: number 60, r10 0) */
    __asm__ volatile("1:\n\tmov $0x1234, %%eax\n\tsyscall\n\tdec %0\n\tjnz 1b\n\t"
                     "xor %%r10d, %%r10d\n\tmov $60, %%eax\n\tsyscall\n\tud2"
                     : "+r"(count) :: "rax", "rcx", "r11", "r10", "memory");
    __builtin_unreachable();
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* serves until the child's exit; the time from its first call */
static double serve(int dev, int how, long count)
{
    struct rulsw_req q[16];
    struct rulsw_rep r[16];
    double t0 = 0;
    long calls = 0;
    for (;;) {
        if (how == 0) {
            struct pollfd pf = { dev, POLLIN, 0 };
            if (poll(&pf, 1, 10000) != 1)
                return -1;
        }
        long n = read(dev, q, (how == 2 ? 16 : 1) * sizeof q[0]);
        if (n <= 0)
            return -1;
        int k = (int)(n / sizeof q[0]);
        if (!t0)
            t0 = now();
        for (int i = 0; i < k; i++) {
            if (q[i].nr == 60) {
                double t = now() - t0;
                r[0] = (struct rulsw_rep){ .magic = RULSW_MAGIC, .kind = RULSW_LINUX, .tag = q[i].tag, .nr = 60 };
                (void)!write(dev, r, sizeof r[0]);
                return calls == count ? t : -1;
            }
            calls++;
            r[i] = (struct rulsw_rep){ .magic = RULSW_MAGIC, .kind = RULSW_DONE, .tag = q[i].tag };
        }
        if (write(dev, r, (size_t)k * sizeof r[0]) != (long)(k * sizeof r[0]))
            return -1;
    }
}

/* the plain costs to compare: a null call, an 80-byte read, a poll of a
   ready file, a pipe's round trip between two processes */
static void baselines(long count)
{
    double t = now();
    for (long i = 0; i < count; i++)
        getppid();
    printf("rulswbench: getppid %.2f us\n", (now() - t) * 1e6 / count);
    int z = open("/dev/zero", O_RDONLY);
    char b[80];
    t = now();
    for (long i = 0; i < count; i++)
        (void)!read(z, b, sizeof b);
    printf("rulswbench: read80 %.2f us\n", (now() - t) * 1e6 / count);
    struct pollfd pf = { z, POLLIN, 0 };
    t = now();
    for (long i = 0; i < count; i++)
        poll(&pf, 1, 0);
    printf("rulswbench: poll1 %.2f us\n", (now() - t) * 1e6 / count);
    close(z);
    int a[2], c[2];
    if (pipe(a) || pipe(c))
        return;
    pid_t pid = fork();
    if (pid == 0) {
        for (long i = 0; i < count; i++)
            if (read(a[0], b, 1) != 1 || write(c[1], b, 1) != 1)
                _exit(1);
        _exit(0);
    }
    t = now();
    for (long i = 0; i < count; i++)
        if (write(a[1], b, 1) != 1 || read(c[0], b, 1) != 1)
            break;
    printf("rulswbench: pipe round trip %.2f us\n", (now() - t) * 1e6 / count);
    waitpid(pid, 0, 0);
    close(a[0]), close(a[1]), close(c[0]), close(c[1]);
}

int main(int argc, char **argv)
{
    long count = argc > 1 ? atol(argv[1]) : 100000;
    int prof = 1;
    int dev = open("/dev/rulsw", O_RDWR);
    if (dev < 0) {
        printf("rulswbench: FAIL open /dev/rulsw (errno %d)\n", errno);
        return 1;
    }
    baselines(count);
    static const char *name[] = { "poll", "read", "batch" };
    int bad = 0;
    for (int how = 0; how < 3; how++) {
        int kp = prof && how == 0 ? open("/proc/kprof", O_RDWR) : -1;
        if (kp >= 0)
            (void)!write(kp, "1", 1);
        pid_t pid = fork();
        if (pid == 0)
            child(dev, count);
        double t = serve(dev, how, count);
        if (kp >= 0)
            (void)!write(kp, "0", 1);
        int st = 0;
        waitpid(pid, &st, 0);
        if (t < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) {
            printf("rulswbench: FAIL %s (status %#x)\n", name[how], st);
            bad = 1;
            continue;
        }
        printf("rulswbench: %s %.2f us per call\n", name[how], t * 1e6 / count);
        if (kp >= 0) {
            static char rep[1 << 16];
            long n = 0, r;
            lseek(kp, 0, SEEK_SET);
            while ((r = read(kp, rep + n, sizeof rep - 1 - n)) > 0)
                n += r;
            rep[n] = 0;
            printf("KPROF-BEGIN\n%sKPROF-END\n", rep);
            close(kp);
        }
    }
    close(dev);
    if (!bad)
        printf("rulswbench: ok\n");
    return bad;
}

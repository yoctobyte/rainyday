/* smptest: more than one CPU, as a program sees it.
   - the counts agree: sysconf, sched_getaffinity, /proc/cpuinfo,
     /sys/devices/system/cpu/online;
   - pinned to each CPU in turn, getcpu says that one;
   - with two or more CPUs, two spinning threads both make progress at
     once, and four take about the time of one;
   - page tables changed by one thread hold at once in another running on
     another CPU (the TLBs are told): after munmap and after mprotect the
     other thread faults;
   - atomics between CPUs: four threads add a million each, with lock add.
   Passes on Linux too. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("smptest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int count_file(const char *path, const char *prefix)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof line, f))
        if (strncmp(line, prefix, strlen(prefix)) == 0)
            n++;
    fclose(f);
    return n;
}

/* "0-3" or "0": how many */
static int online_list(void)
{
    FILE *f = fopen("/sys/devices/system/cpu/online", "r");
    if (!f)
        return -1;
    int a, b, n = fscanf(f, "%d-%d", &a, &b);
    fclose(f);
    return n == 2 ? b - a + 1 : n == 1 ? 1 : -1;
}

static void pin(int cpu)
{
    cpu_set_t s;
    CPU_ZERO(&s);
    CPU_SET(cpu, &s);
    sched_setaffinity(0, sizeof s, &s);
}

/* ---- progress at once ---- */

static volatile int stop;
static volatile long counts[4];

static void *spinner(void *arg)
{
    long i = (long)arg;
    pin((int)i);
    while (!stop)
        counts[i]++;
    return 0;
}

/* ---- the same work, one thread or four ---- */

static void *work(void *arg)
{
    if (arg)
        pin((int)(long)arg - 1);
    volatile unsigned long x = 0;
    for (long i = 0; i < 300000000L; i++)
        x += (unsigned long)i;
    return 0;
}

/* ---- TLBs ---- */

static volatile char *page;
static volatile int reading, faulted;
static sigjmp_buf jb;

static void on_segv(int sig)
{
    (void)sig;
    siglongjmp(jb, 1);
}

/* reads (or writes) the page over and over on CPU 1 until it faults */
static void *toucher(void *arg)
{
    int write = (int)(long)arg;
    pin(1);
    if (sigsetjmp(jb, 1)) {
        faulted = 1;
        return 0;
    }
    double end = now() + 3;
    while (now() < end) {
        if (write)
            page[0]++;
        else
            (void)page[0];
        reading = 1;
    }
    return 0;
}

static int tlb_case(int write, int (*change)(void))
{
    page = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    page[0] = 1;
    reading = faulted = 0;
    pthread_t t;
    pthread_create(&t, 0, toucher, (void *)(long)write);
    while (!reading)
        ;
    usleep(20000);                      /* it is in its loop, the page in its TLB */
    double t0 = now();
    int r = change();
    pthread_join(t, 0);
    double took = now() - t0;
    munmap((void *)page, 4096);
    return r == 0 && faulted && took < 1.0;
}

static int do_unmap(void)
{
    return munmap((void *)page, 4096);
}

static int do_protect(void)
{
    return mprotect((void *)page, 4096, PROT_READ);
}

/* ---- atomics ---- */

static long total;

static void *adder(void *arg)
{
    pin((int)(long)arg);
    for (int i = 0; i < 1000000; i++)
        __atomic_add_fetch(&total, 1, __ATOMIC_RELAXED);
    return 0;
}

int main(void)
{
    struct stat st;
    if (stat("/sys/devices", &st) != 0) {       /* (a bare root: mount it) */
        mkdir("/sys", 0755);
        mount("sysfs", "/sys", "sysfs", 0, 0);
    }
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    cpu_set_t s;
    CPU_ZERO(&s);
    check("getaffinity", sched_getaffinity(0, sizeof s, &s) == 0);
    check("counts agree", n >= 1 && CPU_COUNT(&s) == n &&
                          count_file("/proc/cpuinfo", "processor") == n && online_list() == n);
    for (int c = 0; c < n && c < 8; c++) {
        pin(c);
        usleep(1000);
        unsigned cpu = 99;
        check("getcpu", getcpu(&cpu, 0) == 0 && cpu == (unsigned)c && sched_getcpu() == c);
    }
    CPU_ZERO(&s);
    CPU_SET((int)n, &s);
    check("affinity beyond the CPUs", sched_setaffinity(0, sizeof s, &s) == -1 && errno == EINVAL);
    CPU_ZERO(&s);
    for (int c = 0; c < n; c++)
        CPU_SET(c, &s);
    sched_setaffinity(0, sizeof s, &s);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_segv;
    sigaction(SIGSEGV, &sa, 0);

    if (n >= 2) {
        pthread_t t[2];
        for (long i = 0; i < 2; i++)
            pthread_create(&t[i], 0, spinner, (void *)i);
        usleep(100000);
        long a0 = counts[0], b0 = counts[1];
        usleep(200000);
        long a1 = counts[0], b1 = counts[1];
        stop = 1;
        for (int i = 0; i < 2; i++)
            pthread_join(t[i], 0);
        check("both run at once", a1 > a0 && b1 > b0);

        check("munmap seen by the other CPU", tlb_case(0, do_unmap));
        check("mprotect seen by the other CPU", tlb_case(1, do_protect));

        pthread_t at[4];
        int k = n < 4 ? (int)n : 4;
        for (long i = 0; i < k; i++)
            pthread_create(&at[i], 0, adder, (void *)i);
        for (int i = 0; i < k; i++)
            pthread_join(at[i], 0);
        check("lock add", total == 1000000L * k);
    }
    if (n >= 4) {
        double t0 = now();
        work(0);
        double one = now() - t0;
        pthread_t w[4];
        t0 = now();
        for (long i = 0; i < 4; i++)
            pthread_create(&w[i], 0, work, (void *)(i + 1));
        for (int i = 0; i < 4; i++)
            pthread_join(w[i], 0);
        double four = now() - t0;
        check("four in about the time of one", four < one * 2);
    }
    if (!bad)
        printf("smptest: ok\n");
    return bad;
}

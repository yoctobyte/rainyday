/* timenstest (ticket 0095): time namespaces. unshare(CLONE_NEWTIME) sets the one the children go in;
   /proc/self/timens_offsets written before any process is in it; a child sees CLOCK_MONOTONIC and
   CLOCK_BOOTTIME (and /proc/uptime) moved by them, sleeps to and arms timers at times given in them; the
   parent's clocks stay; the offsets fixed once a process is in it (EACCES); an offset that would take
   the clock below 0 refused (ERANGE). "timenstest: ok" at the end.
     tools/units.sh KERNEL timenstest */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef CLONE_NEWTIME
#define CLONE_NEWTIME 0x80
#endif

static int bad;
static void check(const char *what, int ok)
{
    printf("timenstest: %s %s\n", ok ? "pass:" : "FAIL:", what);
    if (!ok)
        bad = 1;
}

static double secs(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static double uptime(void)
{
    char b[64] = { 0 };
    int fd = open("/proc/uptime", O_RDONLY);
    if (fd < 0 || read(fd, b, sizeof b - 1) <= 0)
        return -1;
    close(fd);
    return atof(b);
}

static int write_offsets(const char *s)
{
    int fd = open("/proc/self/timens_offsets", O_WRONLY);
    if (fd < 0)
        return -errno;
    int r = write(fd, s, strlen(s)) < 0 ? -errno : 0;
    close(fd);
    return r;
}

static void nslink(const char *name, char *out, size_t n)
{
    char p[64];
    snprintf(p, sizeof p, "/proc/self/ns/%s", name);
    ssize_t l = readlink(p, out, n - 1);
    out[l > 0 ? l : 0] = 0;
}

int main(void)
{
    char own[64], kids[64];
    check("an offset before the clock's start refused (ERANGE)",
          unshare(CLONE_NEWTIME) == 0 && write_offsets("monotonic -100000000 0\n") == -ERANGE);
    check("offsets written (monotonic 1000 s, boottime 2000.5 s)",
          write_offsets("monotonic 1000 0\nboottime 2000 500000000\n") == 0);
    nslink("time", own, sizeof own);
    nslink("time_for_children", kids, sizeof kids);
    check("time_for_children is another namespace", strcmp(own, kids) != 0);
    char rd[128] = { 0 };
    int fd = open("/proc/self/timens_offsets", O_RDONLY);
    read(fd, rd, sizeof rd - 1);
    close(fd);
    check("offsets read back", strstr(rd, "monotonic 1000 0") && strstr(rd, "boottime 2000 500000000"));
    double m0 = secs(CLOCK_MONOTONIC), b0 = secs(CLOCK_BOOTTIME), u0 = uptime();
    int pfd[2];
    pipe(pfd);
    pid_t c = fork();
    if (c == 0) {
        double r[8];
        char t[64];
        r[0] = secs(CLOCK_MONOTONIC);
        r[1] = secs(CLOCK_BOOTTIME);
        r[2] = uptime();
        nslink("time", t, sizeof t);
        r[3] = strcmp(t, kids) == 0;
        /* an absolute sleep 200 ms ahead, as the namespace counts */
        struct timespec at;
        clock_gettime(CLOCK_MONOTONIC, &at);
        double before = r[0];
        at.tv_nsec += 200000000;
        if (at.tv_nsec >= 1000000000)
            at.tv_nsec -= 1000000000, at.tv_sec++;
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, 0);
        r[4] = secs(CLOCK_MONOTONIC) - before;
        /* a timerfd armed at an absolute time 200 ms ahead */
        int tf = timerfd_create(CLOCK_MONOTONIC, 0);
        struct itimerspec its = { { 0, 0 }, { 0, 0 } };
        clock_gettime(CLOCK_MONOTONIC, &its.it_value);
        before = its.it_value.tv_sec + its.it_value.tv_nsec / 1e9;
        its.it_value.tv_nsec += 200000000;
        if (its.it_value.tv_nsec >= 1000000000)
            its.it_value.tv_nsec -= 1000000000, its.it_value.tv_sec++;
        timerfd_settime(tf, TFD_TIMER_ABSTIME, &its, 0);
        unsigned long long n;
        read(tf, &n, sizeof n);
        r[5] = secs(CLOCK_MONOTONIC) - before;
        write(pfd[1], r, sizeof r);
        _exit(0);
    }
    double r[8];
    read(pfd[0], r, sizeof r);
    waitpid(c, 0, 0);
    printf("timenstest: parent mono %.3f boot %.3f uptime %.2f; child mono %.3f boot %.3f uptime %.2f;"
           " sleep %.3f timerfd %.3f\n", m0, b0, u0, r[0], r[1], r[2], r[4], r[5]);
    check("the child is in time_for_children", r[3] == 1);
    check("the child's CLOCK_MONOTONIC: 1000 s on", r[0] - m0 > 999.9 && r[0] - m0 < 1001);
    check("the child's CLOCK_BOOTTIME: 2000.5 s on", r[1] - b0 > 2000.4 && r[1] - b0 < 2001.5);
    check("the child's /proc/uptime: 2000 s on", r[2] - u0 > 1999.9 && r[2] - u0 < 2002);
    check("an absolute sleep in the namespace: 200 ms", r[4] > 0.19 && r[4] < 0.5);
    check("an absolute timerfd in the namespace: 200 ms", r[5] > 0.19 && r[5] < 0.5);
    check("the parent's clock stays", secs(CLOCK_MONOTONIC) - m0 < 10);
    check("offsets fixed once a process is in it (EACCES)", write_offsets("monotonic 5 0\n") == -EACCES);
    check("the first namespace's fixed (EACCES)",
          setns(open("/proc/self/ns/time", O_RDONLY), CLONE_NEWTIME) == 0 && write_offsets("monotonic 5 0\n") == -EACCES);
    if (!bad)
        printf("timenstest: ok\n");
    return bad;
}

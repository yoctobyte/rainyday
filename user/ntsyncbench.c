/* /dev/ntsync on its own (ticket 0085): the floor a wait through it can
   reach. Two threads hand a turn back and forth through two auto-reset
   events (NTSYNC_IOC_WAIT_ANY, NTSYNC_IOC_EVENT_SET), N times; then N
   waits on a set manual-reset event. No device: says so.
     gcc -O2 -static -Iinclude/uapi -o ntsyncbench ntsyncbench.c -lpthread */
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <linux/ntsync.h>

#define N 5000
static int dev, a, b;

static int event(int manual, int signaled)
{
    struct ntsync_event_args e = { .manual = (uint32_t)manual, .signaled = (uint32_t)signaled };
    return ioctl(dev, NTSYNC_IOC_CREATE_EVENT, &e);
}

static int wait1(int fd, uint32_t owner)
{
    uint32_t objs[1] = { (uint32_t)fd };
    struct ntsync_wait_args w;
    memset(&w, 0, sizeof w);
    w.timeout = UINT64_MAX;
    w.objs = (uintptr_t)objs;
    w.count = 1;
    w.owner = owner;
    return ioctl(dev, NTSYNC_IOC_WAIT_ANY, &w);
}

static void set(int fd)
{
    uint32_t prev;
    ioctl(fd, NTSYNC_IOC_EVENT_SET, &prev);
}

static void *other(void *p)
{
    (void)p;
    for (int i = 0; i < N; i++) {
        wait1(a, 2);
        set(b);
    }
    return 0;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    dev = open("/dev/ntsync", O_RDWR | O_CLOEXEC);
    if (dev < 0) {
        printf("ntsyncbench: no /dev/ntsync\n");
        return 0;
    }
    a = event(0, 0), b = event(0, 0);
    int m = event(1, 1);
    if (a < 0 || b < 0 || m < 0) {
        printf("ntsyncbench: events not made\n");
        return 1;
    }
    pthread_t t;
    pthread_create(&t, 0, other, 0);
    double t0 = now();
    for (int i = 0; i < N; i++) {
        set(a);
        wait1(b, 1);
    }
    double t1 = now();
    pthread_join(t, 0);
    double t2 = now();
    for (int i = 0; i < N; i++)
        wait1(m, 1);
    double t3 = now();
    printf("ntsyncbench: round trip %.1f us, wait %.1f us\n", (t1 - t0) / N, (t3 - t2) / N);
    return 0;
}

/* reservetest: system calls under memory pressure. Programs hold more memory
   than the machine has (a zram swap disk takes the rest; their pages are one
   word repeated, which costs it next to nothing) and go over it again and
   again, so that no frame stays free. Meanwhile pipes, sockets, processes and
   files are made in a loop: each needs memory of the kernel's own, which
   cannot wait for room. None may fail (ENOMEM, ENFILE...): the kernel keeps a
   reserve that programs' pages do not get (mm/pmm.c). Found by soaktest. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define HOGS 3
#define PIPES 24
#define CROWD 48

static int fails;
static void fail(const char *what, int n)
{
    if (fails++ < 5)
        printf("reservetest: FAIL %s, round %d: errno %d (%s)\n", what, n, errno, strerror(errno));
}

static long mem_kb(const char *key)
{
    static char b[4096];
    int fd = open("/proc/meminfo", O_RDONLY);
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    char *p = strstr(b, key);
    return p ? atol(p + strlen(key)) : -1;
}

static int make_swap(long long bytes)
{
    char t[32];
    int k = sprintf(t, "%lld", bytes), fd = open("/sys/block/zram0/disksize", O_WRONLY);
    if (fd < 0 || write(fd, t, (size_t)k) != k)
        return -1;
    close(fd);
    static union { uint32_t w[1024]; char c[4096]; } h;
    h.w[256] = 1;                       /* version */
    h.w[257] = (uint32_t)(bytes / 4096 - 1);
    memcpy(h.c + 4096 - 10, "SWAPSPACE2", 10);
    fd = open("/dev/zram0", O_WRONLY);
    if (fd < 0 || write(fd, &h, 4096) != 4096)
        return -1;
    close(fd);
    return swapon("/dev/zram0", 0);
}

/* many processes at one time, and half of them exec: each needs tables of its
   own, on some machines several frames in a row (ppc64le's top table is 64 KiB:
   fork and exec failed with megabytes free) */
static void crowd(int n)
{
    int go[2], left = 0;
    pid_t c[CROWD];
    if (pipe2(go, O_CLOEXEC)) {
        fail("pipe2", n);
        return;
    }
    for (int i = 0; i < CROWD; i++) {
        if ((c[i] = fork()) == 0) {
            char b;
            close(go[1]);
            if (read(go[0], &b, 1))     /* (until all are there) */
                _exit(8);
            if (i & 1)
                execl("/proc/self/exe", "reservetest", "child", (char *)0);
            _exit(i & 1 ? 9 : 7);
        }
        if (c[i] < 0)
            fail("fork of a crowd", n);
    }
    close(go[0]), close(go[1]);
    for (int i = 0, st; i < CROWD; i++)
        if (c[i] > 0 && (waitpid(c[i], &st, 0) != c[i] || !WIFEXITED(st) || WEXITSTATUS(st) != 7))
            left++;
    if (left)
        errno = 0, fail("a crowd's end (exec?)", n);
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1)
        return 7;
    setvbuf(stdout, 0, _IOLBF, 0);
    mkdir("/sys", 0755);                /* (a busybox without mount) */
    if (access("/sys/block", F_OK))
        mount("sysfs", "/sys", "sysfs", 0, 0);
    long long ram = mem_kb("MemTotal:") * 1024LL;
    if (make_swap((ram * 3 / 2) & ~4095LL)) {
        printf("reservetest: FAIL a swap disk of zram: errno %d\n", errno);
        return 1;
    }
    size_t each = (size_t)(ram * 12 / 10 / HOGS) & ~(size_t)4095;
    volatile int *round = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    pid_t hog[HOGS];
    for (int i = 0; i < HOGS; i++)
        if ((hog[i] = fork()) == 0) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            unsigned long *m = mmap(0, each, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (m == MAP_FAILED)
                _exit(1);
            for (unsigned long r = 1;; r++, round[i]++)
                for (size_t p = 0; p < each / sizeof *m; p += 4096 / sizeof *m) {
                    if (m[p] != r - 1)
                        _exit(2);
                    for (size_t w = 0; w < 4096 / sizeof *m; w++)
                        m[p + w] = r;
                }
        }
    while (!round[0] || !round[1] || !round[2])         /* (all of it touched once) */
        if (waitpid(-1, 0, WNOHANG) > 0 || usleep(50000))
            break;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int n = 0;
    long least = mem_kb("MemFree:");
    do {
        int p[PIPES][2], s[2], made = 0;
        for (; made < PIPES; made++)
            if (pipe2(p[made], O_CLOEXEC)) {
                fail("pipe2", n);
                break;
            }
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, s))
            fail("socketpair", n);
        else
            close(s[0]), close(s[1]);
        int fd = open("reservetest.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
        if (fd < 0)
            fail("open", n);
        close(fd);
        pid_t c[4];
        for (int i = 0; i < 4; i++) {
            if ((c[i] = fork()) == 0)
                _exit(7);
            if (c[i] < 0)
                fail("fork", n);
        }
        for (int i = 0, st; i < 4; i++)
            if (c[i] > 0 && (waitpid(c[i], &st, 0) != c[i] || !WIFEXITED(st) || WEXITSTATUS(st) != 7))
                errno = 0, fail("a child's end", n);
        if (n % 8 == 0)
            crowd(n);
        while (made--)
            close(p[made][0]), close(p[made][1]);
        long f = mem_kb("MemFree:");
        if (f < least)
            least = f;
        n++;
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while (t.tv_sec - t0.tv_sec < 10);
    unlink("reservetest.tmp");
    for (int i = 0; i < HOGS; i++) {
        if (waitpid(hog[i], 0, WNOHANG))
            errno = 0, fail("a hog ended by itself", i);
        kill(hog[i], SIGKILL), waitpid(hog[i], 0, 0);
    }
    printf("reservetest: %d rounds, %d failures; %lld MiB of RAM, 3 x %zu MiB held, at least %ld KiB free\n", n, fails, ram >> 20, each >> 20, least);
    if (swapoff("/dev/zram0"))
        fail("swapoff", 0);
    int fd = open("/sys/block/zram0/reset", O_WRONLY);
    if (fd >= 0)
        n = (int)write(fd, "1", 1), close(fd);
    printf(fails ? "reservetest: FAILED\n" : "reservetest: ok\n");
    return fails != 0;
}

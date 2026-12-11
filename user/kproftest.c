/* kproftest: /proc/kprof (ticket 0082) samples the kernel while it works,
   gives addresses in the kernel's text, stops when told, and is root's only */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

int main(void)
{
    int fd = open("/proc/kprof", O_RDWR);
    if (fd < 0) { printf("kproftest: FAIL open\n"); return 1; }
    if (write(fd, "1", 1) != 1) { printf("kproftest: FAIL start\n"); return 1; }
    /* kernel work for a second: small reads of /dev/zero */
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int z = open("/dev/zero", O_RDONLY);
    char b[64];
    do {
        for (int i = 0; i < 1000; i++)
            if (read(z, b, sizeof b) != sizeof b) return 1;
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while ((t.tv_sec - t0.tv_sec) * 1000000000L + t.tv_nsec - t0.tv_nsec < 1000000000L);
    (void)!write(fd, "0", 1);
    char buf[17 * 64];
    lseek(fd, 0, SEEK_SET);
    long n = read(fd, buf, sizeof buf), kern = 0, lines = n / 17;
    for (long i = 0; i < lines; i++)
        if (buf[i * 17] == 'f' && buf[i * 17 + 16] == '\n')
            kern++;
    /* stopped: nothing more */
    long total = 0, r;
    lseek(fd, 0, SEEK_SET);
    char big[4096];
    while ((r = read(fd, big, sizeof big)) > 0) total += r;
    usleep(100000);
    long total2 = 0;
    lseek(fd, 0, SEEK_SET);
    while ((r = read(fd, big, sizeof big)) > 0) total2 += r;
    int fails = 0;
    if (lines < 5 || kern != lines) { printf("kproftest: FAIL %ld samples, %ld in kernel text\n", lines, kern); fails++; }
    if (total != total2 || total % 17) { printf("kproftest: FAIL not stopped (%ld, %ld)\n", total, total2); fails++; }
    if (fork() == 0) {
        (void)!setuid(65534);
        int f = open("/proc/kprof", O_RDONLY);
        _exit(f >= 0);
    }
    int st;
    wait(&st);
    if (WEXITSTATUS(st)) { printf("kproftest: FAIL a non-root user opened it\n"); fails++; }
    if (fails) return 1;
    printf("kproftest: ok (%ld samples)\n", total / 17);
    return 0;
}

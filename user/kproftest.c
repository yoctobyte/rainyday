/* kproftest: /proc/kprof (ticket 0082) counts a process's syscalls and
   their kernel time while on, stops when told, and is root's only */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <sys/wait.h>

/* what a virtual machine's host took of all CPUs since the start, in ns */
static unsigned long long stolen(void)
{
    unsigned long long x = 0;
    FILE *f = fopen("/proc/stat", "r");
    if (f) {
        if (fscanf(f, "cpu %*u %*u %*u %*u %*u %*u %*u %llu", &x) != 1) x = 0;
        fclose(f);
    }
    return x * (1000000000ULL / (unsigned long long)sysconf(_SC_CLK_TCK));
}

int main(void)
{
    int fd = open("/proc/kprof", O_RDWR);
    if (fd < 0) { printf("kproftest: FAIL open\n"); return 1; }
    if (write(fd, "1", 1) != 1) { printf("kproftest: FAIL start\n"); return 1; }
    /* kernel work for a second: small reads of /dev/zero */
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    unsigned long long host = stolen();
    int z = open("/dev/zero", O_RDONLY);
    char b[64];
    do {
        for (int i = 0; i < 1000; i++)
            if (read(z, b, sizeof b) != sizeof b) return 1;
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while ((t.tv_sec - t0.tv_sec) * 1000000000L + t.tv_nsec - t0.tv_nsec < 1000000000L);
    (void)!write(fd, "0", 1);
    host = stolen() - host;                 /* (the lock is held over it; it is not the calls' CPU time) */
    /* the report: this process's read(2)s, counted, their time taken */
    static char rep[65536];
    lseek(fd, 0, SEEK_SET);
    long n = 0, r;
    while ((r = read(fd, rep + n, sizeof rep - 1 - n)) > 0) n += r;
    rep[n] = 0;
    char key[64];
    snprintf(key, sizeof key, "kproftest %d %d ", getpid(), (int)SYS_read);
    char *l = strstr(rep, key);
    unsigned long long cnt = 0, ns = 0;
    int fails = 0;
    if (!l || sscanf(l + strlen(key), "%llu %llu", &cnt, &ns) != 2 || cnt < 1000 || ns == 0 || ns / cnt > 1000000) {
        printf("kproftest: FAIL no line for our reads (%llu calls, %llu ns)\n%.400s\n", cnt, ns, rep);
        fails++;
    }
    /* the big lock's holding in our reads: counted, no longer than the reads */
    snprintf(key, sizeof key, "kproftest %d hold%d ", getpid(), (int)SYS_read);
    unsigned long long hc = 0, hns = 0;
    l = strstr(rep, key);
    if (!l || sscanf(l + strlen(key), "%llu %llu", &hc, &hns) != 2 || hc < cnt / 2 || hns == 0 || hns > ns + ns / 2 + host) {
        printf("kproftest: FAIL no lock-hold line for our reads (%llu, %llu ns; reads %llu ns)\n", hc, hns, ns);
        fails++;
    }
    /* stopped: the report stays as it was */
    for (int i = 0; i < 100; i++) (void)!read(z, b, sizeof b);
    static char rep2[65536];
    lseek(fd, 0, SEEK_SET);
    long n2 = 0;
    while ((r = read(fd, rep2 + n2, sizeof rep2 - 1 - n2)) > 0) n2 += r;
    rep2[n2] = 0;
    if (n2 != n || strcmp(rep, rep2)) { printf("kproftest: FAIL not stopped\n"); fails++; }
    if (fork() == 0) {
        (void)!setuid(65534);
        int f = open("/proc/kprof", O_RDONLY);
        _exit(f >= 0);
    }
    int st;
    wait(&st);
    if (WEXITSTATUS(st)) { printf("kproftest: FAIL a non-root user opened it\n"); fails++; }
    if (fails) return 1;
    printf("kproftest: ok (%llu reads, %llu ns each)\n", cnt, ns / cnt);
    return 0;
}

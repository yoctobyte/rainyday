/* speedtest: what basic things cost (ticket 0060), to compare with Linux
   on the same machine: a bare syscall (getppid), 1-byte reads of
   /dev/zero and writes to /dev/null, a 1-byte write and read through a
   pipe in one process, and 200 MB through a pipe to another process in
   4 KiB and 64 KiB writes; fork + wait, fork + exec + wait; a byte
   bounced between two processes through two pipes, and a futex word
   between two processes in shared memory (each round: two switches, a
   wakeup and a pick: ticket 0043). Prints
   ns per operation (the best of 5 rounds: the host may be busy) and MB/s
   (two rounds each). It fails where a 4 KiB read or a 1-byte pipe round
   costs too many bare syscalls (what 0060 found), unless booted with
   kmalloc.poison=1 (regress.sh runs it plain too). Compared with Linux:
   tools/micetest-linux.sh with UNIT=speedtest. Prints "speedtest: ok". */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static double last;                     /* the last report's ns */

static void report(const char *what, double secs, long n)
{
    last = secs / n * 1e9;
    printf("speedtest: %-28s %9.0f ns\n", what, last);
}

static void pipe_stream(size_t chunk, size_t total)
{
    int p[2];
    if (pipe(p) < 0)
        return;
    char *buf = malloc(chunk);
    memset(buf, 'x', chunk);
    double t0 = now();
    pid_t c = fork();
    if (c == 0) {
        close(p[1]);
        while (read(p[0], buf, chunk) > 0)
            ;
        _exit(0);
    }
    close(p[0]);
    for (size_t done = 0; done < total; done += chunk)
        if (write(p[1], buf, chunk) != (ssize_t)chunk)
            break;
    close(p[1]);
    waitpid(c, 0, 0);
    double t = now() - t0;
    printf("speedtest: pipe to a child, %3zu KiB writes %7.0f MB/s (%.2f s for %zu MB)\n", chunk / 1024,
           total / t / 1e6, t, total >> 20);
    free(buf);
}

/* a file in memory (/tmp) of total bytes, read in chunk pieces, against
   memcpy of the same (what a read can at best be: one copy; ticket 0058's
   measure of read's second copy) */
static void file_stream(size_t chunk, size_t total)
{
    char path[] = "/tmp/speedtest.XXXXXX";
    int fd = mkstemp(path);
    char *buf = malloc(chunk), *src = malloc(chunk);
    if (fd < 0 || !buf || !src)
        return;
    unlink(path);
    memset(src, 'x', chunk);
    for (size_t done = 0; done < total; done += chunk)
        if (write(fd, src, chunk) != (ssize_t)chunk)
            return;
    double rd = 1e9, mc = 1e9;
    for (int round = 0; round < 3; round++) {
        double t0 = now();
        for (size_t done = 0; done < total; done += chunk)
            if (pread(fd, buf, chunk, (off_t)done) != (ssize_t)chunk)
                return;
        double t = now() - t0;
        if (t < rd) rd = t;
        t0 = now();
        for (size_t done = 0; done < total; done += chunk) {
            memcpy(buf, src, chunk);
            __asm__ volatile("" : : "r"(buf) : "memory");
        }
        t = now() - t0;
        if (t < mc) mc = t;
    }
    printf("speedtest: file in memory, %4zu KiB reads %7.0f MB/s (memcpy %7.0f MB/s: %.0f%%)\n", chunk / 1024,
           total / rd / 1e6, total / mc / 1e6, 100 * mc / rd);
    close(fd);
    free(buf);
    free(src);
}

/* a byte to a child and back, n times (two pipes) */
static void pingpong_pipe(long n)
{
    int a[2], b[2];
    char c = 0;
    if (pipe(a) < 0 || pipe(b) < 0)
        return;
    pid_t k = fork();
    if (k == 0) {
        close(a[1]), close(b[0]);       /* (so its read sees the end) */
        while (read(a[0], &c, 1) == 1 && write(b[1], &c, 1) == 1)
            ;
        _exit(0);
    }
    for (long i = 0; i < n; i++)
        if (write(a[1], &c, 1) != 1 || read(b[0], &c, 1) != 1)
            break;
    close(a[1]);
    waitpid(k, 0, 0);
    close(a[0]), close(b[0]), close(b[1]);
}

/* a shared word turned 0 -> 1 by this side, 1 -> 0 by a child, each
   waking the other (FUTEX_WAIT/WAKE, shared) */
static long fx(volatile int *w, int op, int v)
{
    return syscall(SYS_futex, w, op, v, 0, 0, 0);
}

static void pingpong_futex(long n)
{
    volatile int *w = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (w == MAP_FAILED)
        return;
    *w = 0;
    pid_t k = fork();
    if (k == 0) {
        for (long i = 0; i < n; i++) {
            while (*w != 1)
                fx(w, FUTEX_WAIT, 0);
            *w = 0;
            fx(w, FUTEX_WAKE, 1);
        }
        _exit(0);
    }
    for (long i = 0; i < n; i++) {
        *w = 1;
        fx(w, FUTEX_WAKE, 1);
        while (*w != 0)
            fx(w, FUTEX_WAIT, 1);
    }
    waitpid(k, 0, 0);
    munmap((void *)w, 4096);
}

#define BEST(what, n, ...) do { \
        double best = 1e9; \
        for (int round = 0; round < 5; round++) { \
            double t0 = now(); \
            for (long i = 0; i < (n); i++) { __VA_ARGS__; } \
            double t = now() - t0; \
            if (t < best) best = t; \
        } \
        report(what, best, n); \
    } while (0)

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "true"))
        return 0;
    int z = open("/dev/zero", O_RDONLY), nl = open("/dev/null", O_WRONLY);
    char c = 0;
    int p[2];
    if (pipe(p) < 0)
        return 1;
    static char big[65536];
    long r = 0;
    BEST("getppid", 50000, syscall(SYS_getppid));
    double bare = last;
    BEST("read 1 byte of /dev/zero", 50000, r += read(z, &c, 1));
    BEST("write 1 byte to /dev/null", 50000, r += write(nl, &c, 1));
    BEST("pipe: write 1 + read 1", 50000, r += write(p[1], &c, 1); r += read(p[0], &c, 1));
    double pipe1 = last;
    BEST("read 4 KiB of /dev/zero", 5000, r += read(z, big, 4096));
    double read4k = last;
    BEST("read 64 KiB of /dev/zero", 1000, r += read(z, big, 65536));
    for (int round = 0; round < 2; round++) {
        pipe_stream(4096, 200 << 20);
        pipe_stream(65536, 200 << 20);
    }
    file_stream(65536, 64 << 20);
    file_stream(1 << 20, 64 << 20);
    BEST("pipe ping-pong, two processes", 1, pingpong_pipe(20000));
    printf("speedtest: %-28s %9.0f ns a round\n", "(pipe ping-pong)", last / 20000);
    BEST("futex ping-pong, two processes", 1, pingpong_futex(20000));
    printf("speedtest: %-28s %9.0f ns a round\n", "(futex ping-pong)", last / 20000);
    BEST("fork + wait", 100, pid_t k = fork(); if (k == 0) _exit(0); waitpid(k, 0, 0));
    BEST("fork + exec + wait", 60, pid_t k = fork(); if (k == 0) { execl("/proc/self/exe", "speedtest", "true", (char *)0); execl(argv[0], "speedtest", "true", (char *)0); _exit(1); } waitpid(k, 0, 0));
    /* against the bare syscall in the same run (so a busy host or a slower
       compiler's kernel moves both): a 4 KiB read was 18 times one while
       the kernel's large blocks were mapped and unmapped on each call, a
       1-byte pipe round 11 times while a wakeup scanned every process
       slot (ticket 0060); Linux: 1.7 and 3 */
    int bad = 0;
    char cmd[512] = "";
    FILE *cf = fopen("/proc/cmdline", "r");
    if (cf) {
        if (!fgets(cmd, sizeof cmd, cf))
            cmd[0] = 0;
        fclose(cf);
    }
    if (strstr(cmd, "kmalloc.poison=1")) {     /* (every reuse of a block checked byte by byte: no speed to judge) */
        printf("speedtest: (booted with kmalloc.poison=1: the checks skipped; they run in a plain boot)\n");
        read4k = pipe1 = 0;
    }
    if (read4k > 5 * bare)
        printf("speedtest: FAIL a 4 KiB read is %.1f bare syscalls (more than 5)\n", read4k / bare), bad = 1;
    if (pipe1 > 6 * bare)
        printf("speedtest: FAIL a 1-byte pipe round is %.1f bare syscalls (more than 6)\n", pipe1 / bare), bad = 1;
    if (bad || r <= 0)
        return 1;
    printf("speedtest: ok\n");
    return 0;
}

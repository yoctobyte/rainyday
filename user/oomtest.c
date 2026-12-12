/* Rainyday: out of memory at a page fault (ticket 0110). A child touches
   anonymous memory until there is none left: it must die of SIGKILL (the
   OOM killer's), never SIGSEGV, having had most of the machine's memory;
   the memory comes back after. The parent (oom_score_adj -1000) is never
   chosen. A second child with oom_score_adj 1000 and little memory is
   chosen before a bigger one with 0. Prints "oomtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("oomtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static long meminfo(const char *key)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[128];
    long v = -1;
    size_t n = strlen(key);
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, key, n) == 0 && line[n] == ':')
            v = atol(line + n + 1);
    if (f)
        fclose(f);
    return v;
}

static void set_adj(int v)
{
    char b[16];
    int fd = open("/proc/self/oom_score_adj", O_WRONLY);
    snprintf(b, sizeof b, "%d", v);
    check("oom_score_adj", fd >= 0 && write(fd, b, strlen(b)) > 0);
    if (fd >= 0)
        close(fd);
}

/* touch pages of a huge mapping until killed; MB done reported through w */
static void hog(int w, long limit_mb)
{
    size_t len = (size_t)64 << 30;
    char *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED)
        _exit(3);
    for (size_t off = 0; off < len; off += 4096) {
        m[off] = 1;
        if ((off & ((1 << 20) - 1)) == 0) {
            int mb = (int)(off >> 20);
            (void)!write(w, &mb, sizeof mb);
            if (limit_mb && mb >= limit_mb) {
                pause();            /* (holds its memory: waits to be chosen, or not) */
                _exit(0);
            }
        }
    }
    _exit(4);
}

static long run_to_death(int *status, pid_t extra)
{
    int p[2];
    check("pipe", pipe(p) == 0);
    pid_t c = fork();
    if (c == 0) {
        close(p[0]);
        set_adj(0);
        hog(p[1], 0);
    }
    close(p[1]);
    int mb, last = 0;
    while (read(p[0], &mb, sizeof mb) == sizeof mb)
        last = mb;
    close(p[0]);
    check("waitpid", waitpid(c, status, 0) == c);
    (void)extra;
    return last;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    set_adj(-1000);
    long total = meminfo("MemTotal"), free0 = meminfo("MemFree");
    check("meminfo", total > 0 && free0 > 0);

    /* 1. one hog: killed by SIGKILL, after taking most of the free memory */
    int st;
    long mb = run_to_death(&st, 0);
    check("the hog died of SIGKILL", WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV)
        printf("oomtest: FAIL a SIGSEGV for a valid access (no memory)\n");
    check("it had most of the free memory", mb * 1024 > free0 / 2);
    long free1 = meminfo("MemFree");
    check("the memory came back", free1 > free0 * 3 / 4);

    /* 2. a small process with oom_score_adj 1000 goes first, before a
       bigger one with 0 */
    int p[2];
    check("pipe", pipe(p) == 0);
    pid_t small = fork();
    if (small == 0) {
        close(p[0]);
        set_adj(1000);
        hog(p[1], 16);
    }
    close(p[1]);
    int m;
    while (read(p[0], &m, sizeof m) == sizeof m && m < 16)
        ;
    long mb2 = run_to_death(&st, small);
    int sst;
    pid_t w = waitpid(small, &sst, WNOHANG);
    check("the oom_score_adj 1000 one was chosen first", w == small && WIFSIGNALED(sst) && WTERMSIG(sst) == SIGKILL);
    check("then the big one", WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL && mb2 > 16);
    if (w == 0) {
        kill(small, SIGKILL);
        waitpid(small, 0, 0);
    }
    close(p[0]);
    printf("oomtest: hog had %ld MiB of %ld MiB free (%ld total)\n", mb, free0 / 1024, total / 1024);
    if (!bad)
        printf("oomtest: ok\n");
    return bad;
}

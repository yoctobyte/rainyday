/* smapstest: /proc/PID/smaps and smaps_rollup (0216). A 4 MiB anonymous
   region, 1 MiB of it touched: its block says Size 4096, Rss, Anonymous
   and Private_Dirty 1024; after a fork (both hold the pages) Shared_Dirty
   1024 and Pss 512; smaps_rollup's Rss as VmRSS; maps and smaps list the
   same regions. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

static int fails;

static void check(const char *what, int ok)
{
    printf("smapstest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
}

static char text[1 << 20];

static long slurp(const char *path)
{
    int fd = open(path, O_RDONLY);
    long n = 0, r;
    while (fd >= 0 && (r = read(fd, text + n, sizeof text - 1 - (size_t)n)) > 0)
        n += r;
    if (fd >= 0)
        close(fd);
    text[n] = 0;
    return fd >= 0 ? n : -1;
}

/* the field's kB in the block of the region starting at start (0: the first block) */
static long field(uintptr_t start, const char *name)
{
    char head[32];
    snprintf(head, sizeof head, "%012lx-", (unsigned long)start);
    char *b = start ? strstr(text, head) : text;
    if (!b)
        return -1;
    char *next = strchr(b, '\n');
    char *end = next ? next + 1 : b;
    while (*end && !(end[0] >= '0' && end[0] <= '9') && !(end[0] >= 'a' && end[0] <= 'f'))
        end = strchr(end, '\n') ? strchr(end, '\n') + 1 : end + strlen(end);
    char *f = strstr(b, name);
    if (!f || (*end && f > end))
        return -1;
    return atol(f + strlen(name) + 1);
}

static long lines(const char *path, const char *with)
{
    if (slurp(path) < 0)
        return -1;
    long k = 0;
    for (char *p = text; *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : p + strlen(p))
        if (!with || !strncmp(p, with, strlen(with)) || (with[0] == '*' && strchr("0123456789abcdef", *p)))
            k++;
    return k;
}

int main(void)
{
    uint8_t *m = mmap(0, 4 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    madvise(m, 4 << 20, MADV_NOHUGEPAGE);  /* (else a touch brings in a whole 2 MiB page) */
    memset(m, 7, 1 << 20);
    uintptr_t a = (uintptr_t)m;
    check("smaps there", slurp("/proc/self/smaps") > 0);
    long size = field(a, "Size:"), rss = field(a, "Rss:"), anon = field(a, "Anonymous:"),
         pd = field(a, "Private_Dirty:"), swap = field(a, "Swap:");
    printf("smapstest: (Size %ld, Rss %ld, Anonymous %ld, Private_Dirty %ld, Swap %ld)\n", size, rss, anon, pd, swap);
    check("Size 4096 kB", size == 4096);
    check("Rss 1024 kB", rss == 1024);
    check("Anonymous 1024 kB", anon == 1024);
    check("Private_Dirty 1024 kB", pd == 1024);
    check("Swap 0 kB", swap == 0);
    check("VmFlags", strstr(text, "VmFlags: rd wr") != 0);
    int q[2], q2[2];
    pipe(q);
    pipe(q2);
    pid_t c = fork();
    if (c == 0) {
        char x = 0;
        write(q[1], &x, 1);
        read(q2[0], &x, 1);
        _exit(0);
    }
    char x;
    read(q[0], &x, 1);
    slurp("/proc/self/smaps");
    long sd = field(a, "Shared_Dirty:"), pss = field(a, "Pss:");
    printf("smapstest: (after the fork: Shared_Dirty %ld, Pss %ld)\n", sd, pss);
    check("forked: Shared_Dirty 1024 kB", sd == 1024);
    check("forked: Pss 512 kB", pss >= 508 && pss <= 516);
    write(q2[1], &x, 1);
    waitpid(c, 0, 0);
    slurp("/proc/self/status");
    long vmrss = field(0, "VmRSS:");
    slurp("/proc/self/smaps_rollup");
    long rr = field(0, "Rss:");
    printf("smapstest: (VmRSS %ld, smaps_rollup's Rss %ld)\n", vmrss, rr);
    check("smaps_rollup: [rollup], Rss as VmRSS", strstr(text, "[rollup]") && rr > 1000 && rr >= vmrss - 64 && rr <= vmrss + 64);
    long nm = lines("/proc/self/maps", 0), ns = lines("/proc/self/smaps", "*");
    printf("smapstest: (maps %ld lines, smaps %ld region lines)\n", nm, ns);
    check("smaps: a block for each region of maps", nm > 3 && nm == ns);
    printf("smapstest: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}

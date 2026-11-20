/* Rainyday: a frame's reference count cannot wrap (ticket 0018).
   Counts were 16 bits: one memfd page mapped 140 times by a parent, then
   held by 480 forked children (each fork adds a reference per mapping),
   is 67,340 references: the count wrapped, and once the children had
   gone the frame was freed while the parent still mapped it. Here the
   parent's page must keep its contents through the children's exits and
   a round of memory churn. Also: a process gets ENOMEM, not more regions,
   past the map limit (/proc/sys/vm/max_map_count: 65530 on Rainyday as
   on Linux by default), checked by splitting one region page by page, in
   under 30 seconds (the regions were a list walked at every step: 16
   minutes; a tree now, ticket 0045), and skipped where the limit is
   larger than 100,000.
   Prints "reftest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define NMAP   140
#define NCHILD 480

static int fail(const char *what, int err)
{
    printf("reftest: FAIL %s (errno %d)\n", what, err);
    return 1;
}

int main(int argc, char **argv)
{
    int fd = memfd_create("reftest", 0);
    if (fd < 0 || ftruncate(fd, 4096) < 0)
        return fail("memfd", errno);
    char *m[NMAP];
    for (int i = 0; i < NMAP; i++) {
        m[i] = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m[i] == MAP_FAILED)
            return fail("mmap", errno);
        m[i][0] = 'R';                  /* (each map faults the page in: a reference) */
    }
    strcpy(m[0], "reftest marker");
    pid_t kids[NCHILD];
    int n = 0;
    for (; n < NCHILD; n++) {
        kids[n] = fork();
        if (kids[n] < 0)
            break;                      /* (a full process table: fewer, still past 65,536) */
        if (kids[n] == 0) {
            pause();
            _exit(0);
        }
    }
    if ((long)n * NMAP + NMAP <= 65536)
        return fail("not enough children to pass 65,536 references", errno);
    for (int i = 0; i < n; i++)
        kill(kids[i], SIGKILL);
    for (int i = 0; i < n; i++)
        waitpid(kids[i], 0, 0);
    for (int i = 1; i < NMAP; i++)
        munmap(m[i], 4096);
    /* churn: if the frame was freed, it is reused and overwritten here */
    for (int round = 0; round < 4; round++) {
        size_t len = 64 << 20;
        char *c = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (c == MAP_FAILED)
            return fail("churn mmap", errno);
        memset(c, 0x5A, len);
        munmap(c, len);
    }
    char back[32] = { 0 };
    if (strcmp(m[0], "reftest marker") != 0 || pread(fd, back, 14, 0) != 14 ||
        strcmp(back, "reftest marker") != 0)
        return fail("the page lost its contents: freed while mapped", 0);

    /* the map limit: one region split page by page by mprotect */
    long limit = 65530;
    FILE *mc = fopen("/proc/sys/vm/max_map_count", "r");
    if (mc) {
        if (fscanf(mc, "%ld", &limit) != 1)
            limit = 65530;
        fclose(mc);
    }
    size_t i = 0;
    (void)argc, (void)argv;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (limit <= 100000) {
        size_t pages = (size_t)limit + 2000;
        char *r = mmap(0, pages * 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (r == MAP_FAILED)
            return fail("big region", errno);
        for (; i < pages; i += 2)
            if (mprotect(r + i * 4096, 4096, PROT_READ | PROT_WRITE) < 0)
                break;
        if (i >= pages)
            return fail("no map limit: every split succeeded", 0);
        if (errno != ENOMEM)
            return fail("past the map limit not ENOMEM", errno);
        munmap(r, pages * 4096);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double took = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        printf("reftest: %ld regions in %.1f s\n", limit, took);
        if (took > 30)
            return fail("the map limit took more than 30 s (the regions walked as a list?)", 0);
    } else {
        printf("reftest: (max_map_count %ld: the limit part skipped)\n", limit);
    }
    printf("reftest: %d children x %d maps; regions refused after %zu splits\n", n, NMAP, i);
    printf("reftest: ok\n");
    return 0;
}

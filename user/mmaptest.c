/* Rainyday: where mmap puts a mapping (no address asked for): the highest gap
   that fits, below the mmap base, never over another mapping. Many
   mappings of 1-4 pages, every third unmapped, more made: each page keeps
   the mark written into it (nothing was mapped over it). A hole cut in
   the middle of the newest mapping is the highest gap: a mapping of its
   size goes there. Also prints how long 2000 small mappings take among
   ~1000 regions (each placement used to walk the region list at every
   step down: milliseconds a call in a desktop program).
   Prints "mmaptest: ok". */
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define N 1000
static char *at[N];
static int pages[N];

static int fail(const char *what)
{
    printf("mmaptest: FAIL %s\n", what);
    return 1;
}

/* (every other one executable too: neighbours that differ are not joined
   into one region, as a program's libraries are not) */
static int flip;
static char *map(int np)
{
    int prot = PROT_READ | PROT_WRITE | (flip++ & 1 ? PROT_EXEC : 0);
    char *p = mmap(0, (size_t)np * 4096, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}

static void mark(int i)
{
    for (int k = 0; k < pages[i]; k++)
        *(int *)(at[i] + k * 4096) = i * 8 + k;
}

static int marked(int i)
{
    for (int k = 0; k < pages[i]; k++)
        if (*(int *)(at[i] + k * 4096) != i * 8 + k)
            return 0;
    return 1;
}

int main(void)
{
    unsigned seed = 12345;
    for (int i = 0; i < N; i++) {
        seed = seed * 1103515245 + 12345;
        pages[i] = 1 + (seed >> 16) % 4;
        if (!(at[i] = map(pages[i])))
            return fail("mmap");
        mark(i);
    }
    for (int i = 0; i < N; i += 3) {
        munmap(at[i], (size_t)pages[i] * 4096);
        at[i] = 0;
    }
    for (int i = 0; i < N; i += 3) {          /* the holes again, and more */
        if (!(at[i] = map(pages[i])))
            return fail("mmap again");
        mark(i);
    }
    for (int i = 0; i < N; i++)
        if (!marked(i))
            return fail("a mapping went over another");

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    char *more[2000];
    for (int i = 0; i < 2000; i++)
        if (!(more[i] = map(1)))
            return fail("mmap (timed)");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long us = (t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000;
    for (int i = 0; i < 2000; i++)
        munmap(more[i], 4096);

    flip = 0;
    char *a = map(10);                        /* the highest: a hole in its middle */
    if (!a)
        return fail("mmap 10");
    munmap(a + 4 * 4096, 3 * 4096);
    flip = 0;
    char *b = map(3);
    if (b != a + 4 * 4096)
        return fail("the hole is not where the next mapping of its size went");
    for (int i = 0; i < N; i++)
        if (!marked(i))
            return fail("a mapping went over another (at the end)");
    printf("mmaptest: 2000 one-page mappings among %d regions: %ld us\n", N, us);
    printf("mmaptest: ok\n");
    return 0;
}

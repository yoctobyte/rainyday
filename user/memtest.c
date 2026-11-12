/* Gibux: mremap. Shrink, grow in place, move (the data comes along), a fixed
   destination, and the old range gone afterwards. Prints "memtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int fail(const char *what)
{
    printf("memtest: FAIL %s (errno %d)\n", what, errno);
    return 1;
}

static int filled(const char *p, size_t n, char c)
{
    for (size_t i = 0; i < n; i++)
        if (p[i] != c)
            return 0;
    return 1;
}

int main(void)
{
    size_t pg = 4096;
    char *a = mmap(0, 8 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (a == MAP_FAILED)
        return fail("mmap");
    memset(a, 'a', 8 * pg);

    /* shrink: same address, the tail gone */
    if (mremap(a, 8 * pg, 4 * pg, 0) != a || !filled(a, 4 * pg, 'a'))
        return fail("shrink");
    if (mincore(a + 5 * pg, pg, (unsigned char[1]){0}) == 0)
        return fail("shrunk tail still mapped");

    /* grow without moving, when nothing follows (reserve the room first) */
    char *b = mmap(0, 16 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    munmap(b + 4 * pg, 12 * pg);
    memset(b, 'b', 4 * pg);
    char *b2 = mremap(b, 4 * pg, 12 * pg, 0);
    if (b2 != b || !filled(b, 4 * pg, 'b'))
        return fail("grow in place");
    memset(b + 4 * pg, 'B', 8 * pg);    /* the new part is usable */

    /* grow by moving: blocked in place by another mapping */
    char *c = mmap(0, 5 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(c, 'c', 4 * pg);
    if (mprotect(c + 4 * pg, pg, PROT_READ) < 0)   /* its last page: a region of its own */
        return fail("blocker");
    if (mremap(c, 4 * pg, 64 * pg, 0) != MAP_FAILED || errno != ENOMEM)
        return fail("grow without MAYMOVE should fail");
    char *c2 = mremap(c, 4 * pg, 64 * pg, MREMAP_MAYMOVE);
    if (c2 == MAP_FAILED || c2 == c || !filled(c2, 4 * pg, 'c'))
        return fail("move");
    c2[63 * pg] = 'z';
    if (msync(c, pg, 0) == 0 || errno != ENOMEM)
        return fail("old range still mapped");

    /* a fixed destination */
    char *d = mmap(0, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    char *where = mmap(0, 8 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(d, 'd', 2 * pg);
    if (mremap(d, 2 * pg, 3 * pg, MREMAP_MAYMOVE | MREMAP_FIXED, where + pg) != where + pg ||
        !filled(where + pg, 2 * pg, 'd'))
        return fail("fixed");
    printf("memtest: ok\n");
    return 0;
}

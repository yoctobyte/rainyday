/* Rainyday: one checked user range for every memory call (ticket 0019).
   Lengths that wrap the address space or run past the user half must
   fail (EINVAL or ENOMEM), and nothing outside the range may change:
   brk to the top of the address space (its end rounded to 0, and the
   heap was dropped), mremap with an old_size that wraps (it slipped past
   the region check), munmap, mprotect, madvise, mincore, msync, mlock
   with wrapping lengths, MAP_FIXED across the end of the user half.
   MAP_FIXED_NOREPLACE: EEXIST on a region, fine in a gap.
   Prints "rangetest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define PG 4096UL
#define USER_TOP 0x0000800000000000UL

static int bad;

static void fail(const char *what, long r)
{
    printf("rangetest: FAIL %s (returned %ld, errno %d)\n", what, r, errno);
    bad = 1;
}

/* r must be -1 with EINVAL or ENOMEM */
static void refused(const char *what, long r)
{
    if (r != -1 || (errno != EINVAL && errno != ENOMEM))
        fail(what, r);
}

static int intact(const char *p, size_t len, char c)
{
    for (size_t i = 0; i < len; i += PG)
        if (p[i] != c)
            return 0;
    return 1;
}

int main(void)
{
    /* the heap: a page written, then brk asked for the top */
    uint64_t b0 = (uint64_t)syscall(SYS_brk, 0);
    uint64_t b1 = (uint64_t)syscall(SYS_brk, b0 + 4 * PG);
    if (b1 != b0 + 4 * PG)
        fail("brk grow", (long)b1);
    memset((void *)b0, 'h', 4 * PG);
    uint64_t asks[] = { ~0UL, ~0UL - PG + 2, USER_TOP + PG, 0xffff800000000000UL };
    for (int i = 0; i < 4; i++) {
        uint64_t r = (uint64_t)syscall(SYS_brk, asks[i]);
        if (r != b1)
            fail("brk past the user half moved the break", (long)r);
    }
    if (!intact((char *)b0, 4 * PG, 'h'))
        fail("the heap changed under a refused brk", 0);

    /* a mapping and its neighbours */
    char *m = mmap(0, 16 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED)
        fail("mmap", -1);
    memset(m, 'm', 16 * PG);
    char *p = m + 4 * PG;                       /* (a page inside) */
    /* (lengths that wrap; one that only runs past the user half is not
       here: Linux's mprotect changes the regions it reaches before it
       finds the hole) */
    uint64_t wraps[] = { -PG, ~0UL, (uint64_t)-(intptr_t)p, (uint64_t)-(intptr_t)p + PG };
    for (int i = 0; i < 4; i++) {
        uint64_t len = wraps[i];
        refused("munmap wrapping", syscall(SYS_munmap, p, len));
        refused("mprotect wrapping", syscall(SYS_mprotect, p, len, PROT_NONE));
        long r = syscall(SYS_madvise, p, len, MADV_DONTNEED);
        if (r == 0)
            fail("madvise DONTNEED wrapping", r);
        unsigned char vec[16];
        refused("mincore wrapping", syscall(SYS_mincore, p, len, vec));
        if (len != ~0UL) {              /* (~0 rounds to 0 pages in these: Linux answers 0) */
            refused("msync wrapping", syscall(SYS_msync, p, len, MS_ASYNC));
            refused("mlock wrapping", syscall(SYS_mlock, p, len));
        }
        long q = syscall(SYS_mremap, p, len, PG, MREMAP_MAYMOVE, 0);
        if (q != -1)
            fail("mremap with a wrapping old_size", q);
        if (!intact(m, 16 * PG, 'm'))
            fail("the mapping changed under a refused call", (long)i);
        if (!intact((char *)b0, 4 * PG, 'h'))
            fail("the heap changed under a refused call", (long)i);
    }

    /* past the user half, not wrapping: refused where nothing changes first */
    refused("munmap past the user half", syscall(SYS_munmap, p, USER_TOP));
    unsigned char v1[16];
    refused("mincore past the user half", syscall(SYS_mincore, p, USER_TOP, v1));
    if (!intact(m, 16 * PG, 'm'))
        fail("the mapping changed under a refused call past the user half", 0);

    /* MAP_FIXED across the end of the user half */
    void *t = mmap((void *)(USER_TOP - PG), 2 * PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (t != MAP_FAILED)
        fail("MAP_FIXED past the user half", (long)t);

    /* MAP_FIXED_NOREPLACE: refused on the mapping, fine just past it */
    void *n = mmap(m + 8 * PG, PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (n != MAP_FAILED || errno != EEXIST)
        fail("MAP_FIXED_NOREPLACE over a mapping not EEXIST", (long)n);
    munmap(m + 12 * PG, 4 * PG);
    n = mmap(m + 12 * PG, 4 * PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (n != m + 12 * PG)
        fail("MAP_FIXED_NOREPLACE in a gap", (long)n);
    if (!intact(m, 12 * PG, 'm'))
        fail("the mapping changed under NOREPLACE", 0);

    /* and the ordinary calls still work */
    if (mprotect(m, 4 * PG, PROT_READ) || madvise(m, 4 * PG, MADV_DONTNEED) ||
        mremap(m, 4 * PG, 2 * PG, 0) != m || munmap(m, 16 * PG))
        fail("the ordinary calls", -1);
    if (bad)
        return 1;
    printf("rangetest: ok\n");
    return 0;
}

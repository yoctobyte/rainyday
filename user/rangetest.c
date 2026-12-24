/* Rainyday: one checked user range for every memory call (ticket 0019).
   Lengths that wrap the address space or run past the user half must
   fail (EINVAL or ENOMEM), and nothing outside the range may change:
   brk to the top of the address space (its end rounded to 0, and the
   heap was dropped), mremap with an old_size that wraps (it slipped past
   the region check), munmap, mprotect, madvise, mincore, msync, mlock
   with wrapping lengths, MAP_FIXED across the end of the user half.
   MAP_FIXED_NOREPLACE: EEXIST on a region, fine in a gap; it, msync and
   mincore over a 16 TiB PROT_NONE region take no time (they went page by
   page: 2^32 steps under the kernel's lock; ticket 0031).
   Prints "rangetest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define PG 4096UL
#ifdef __aarch64__
#define USER_TOP 0x0001000000000000UL
#elif defined __s390x__
#define USER_TOP 0x0000040000000000UL
#elif defined __riscv && __riscv_xlen == 64
#define USER_TOP 0x0000004000000000UL
#elif defined __arm__ || defined __i386__ || defined __mips__ || defined __riscv
#ifdef __mips__
#define USER_TOP 0x7FFF8000UL
#define KERNEL   0x80000000UL
#else
#define USER_TOP 0x80000000UL
#define KERNEL   0xC0000000UL
#endif
#else
#define USER_TOP 0x0000800000000000UL
#endif
#ifndef KERNEL
#define KERNEL   0xffff800000000000UL
#endif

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
    /* part of the heap marked otherwise (glibc's malloc: MADV_HUGEPAGE), then
       protected: it still grows, shrinks and holds its data */
    uint64_t top = b0 + 4 * PG;
    for (int i = 0; i < 2; i++) {
        memset((void *)b0, 'x', 4 * PG);
        if (i ? mprotect((void *)(b0 + 2 * PG), 2 * PG, PROT_READ) : madvise((void *)(b0 + PG), 3 * PG, 14))
            fail("marking part of the heap", i);
        if ((uint64_t)syscall(SYS_brk, top + 4 * PG) != top + 4 * PG)
            fail("brk growing a heap in parts", i);
        else
            memset((void *)top, 'y', 4 * PG);
        if (!intact((char *)b0, 4 * PG, 'x'))
            fail("the heap's data after growing", i);
        if ((uint64_t)syscall(SYS_brk, b0) != b0 || (uint64_t)syscall(SYS_brk, top) != top)
            fail("brk back to its start and up", i);
        else if (!intact((char *)b0, 4 * PG, 0))
            fail("the heap taken again is not zeroed", i);
    }
    memset((void *)b0, 'h', 4 * PG);
    uint64_t asks[] = { ~0UL, ~0UL - PG + 2, USER_TOP + PG, KERNEL };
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

    /* a huge region: by regions, not page by page */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    uint64_t big = USER_TOP / 8;           /* 16 TiB where that is 128 */
    char *h = mmap(0, big, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (h != MAP_FAILED) {
        unsigned char v;
        void *x = mmap(h + PG, PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (x != MAP_FAILED || errno != EEXIST)
            fail("MAP_FIXED_NOREPLACE inside a huge region not EEXIST", (long)x);
        if (msync(h, big, MS_ASYNC))
            fail("msync of a huge region", -1);
        if (mincore(h, big, (unsigned char *)8) == 0 || errno != EFAULT)
            fail("mincore of a huge region into a bad vector not EFAULT", -1);
        if (mincore(h + big - PG, PG, &v))
            fail("mincore of a huge region's last page", -1);
        munmap(h, big);
    } else {
        fail("mmap of an eighth of the address space PROT_NONE", -1);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (t1.tv_sec - t0.tv_sec > 2)
        fail("a huge region took seconds", t1.tv_sec - t0.tv_sec);

    /* and the ordinary calls still work */
    if (mprotect(m, 4 * PG, PROT_READ) || madvise(m, 4 * PG, MADV_DONTNEED) ||
        mremap(m, 4 * PG, 2 * PG, 0) != m || munmap(m, 16 * PG))
        fail("the ordinary calls", -1);
    if (bad)
        return 1;
    printf("rangetest: ok\n");
    return 0;
}

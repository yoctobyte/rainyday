/* Rainyday: where mmap puts things. Space that was unmapped is used again; a
   free hint address is taken, a taken one is not (and what is there stays);
   a mapping never lands on one made with MAP_FIXED; mremap's move finds
   room the same way; many small anonymous mappings one below the other
   become one region, as on Linux (else placing each walks them all).
   Prints "maptest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("maptest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static char *anon(void *hint, size_t len)
{
    char *p = mmap(hint, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}

static int overlaps(char *a, size_t al, char *b, size_t bl)
{
    return a < b + bl && b < a + al;
}

/* lines in /proc/self/maps */
static int regions(void)
{
    FILE *f = fopen("/proc/self/maps", "r");
    char l[512];
    int n = 0;
    while (f && fgets(l, sizeof l, f))
        n++;
    if (f)
        fclose(f);
    return n;
}

int main(void)
{
    enum { K64 = 65536, M1 = 1 << 20 };

    /* a hole is used again */
    char *a = anon(0, K64), *b = anon(0, K64), *c = anon(0, K64);
    check("three", a && b && c);
    memset(a, 'a', K64);
    memset(c, 'c', K64);
    check("unmap the middle", munmap(b, K64) == 0);
    char *b2 = anon(0, K64);
    check("hole reused", b2 == b);
    check("neighbours intact", a[0] == 'a' && a[K64 - 1] == 'a' && c[0] == 'c' && c[K64 - 1] == 'c');

    /* map and unmap a thousand times: the same place */
    char *first = anon(0, M1), *last = first;
    munmap(first, M1);
    for (int i = 0; i < 1000; i++) {
        last = anon(0, M1);
        if (!last)
            break;
        munmap(last, M1);
    }
    check("no drift", first && last == first);

    /* hints */
#if (defined __riscv && __riscv_xlen == 64) || defined __s390x__
    char *want = (char *)0x1000000000UL;    /* (Sv39: 256 GiB for a program; s390x: 4 TiB) */
#elif defined __arm__ || defined __i386__ || defined __mips__ || defined __riscv
    char *want = (char *)0x40000000UL;
#else
    char *want = (char *)0x200000000000UL;
#endif
    char *h = anon(want, K64);
    check("free hint taken", h == want);
    memset(h, 'h', K64);
    char *h2 = anon(want, K64);
    check("taken hint not", h2 && h2 != want && !overlaps(h2, K64, h, K64) && h[0] == 'h');
    char *odd = anon(want + K64 + 123, 4096);
    check("unaligned hint", odd && ((uintptr_t)odd & 4095) == 0);

    /* MAP_FIXED just below the newest mapping: later ones go around it */
    char *top = anon(0, K64);
    char *fixed = mmap(top - 4 * M1, M1, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    check("fixed", fixed == top - 4 * M1);
    memset(fixed, 'f', M1);
    int clash = 0;
    for (int i = 0; i < 8; i++) {
        char *n = anon(0, M1);
        if (!n || overlaps(n, M1, fixed, M1))
            clash = 1;
        else
            memset(n, 'n', M1);
    }
    check("around the fixed one", !clash && fixed[0] == 'f' && fixed[M1 - 1] == 'f');

    /* mremap moving: room found the same way, not over anything */
    char *m = anon(0, K64);
    memset(m, 'm', K64);
    char *g = mremap(m, K64, 16 * M1, MREMAP_MAYMOVE);
    check("mremap", g != MAP_FAILED && g[0] == 'm' && !overlaps(g, 16 * M1, fixed, M1) &&
                    !overlaps(g, 16 * M1, a, K64) && fixed[0] == 'f');

    /* 4000 one-page mappings, as musl's malloc makes them: a few regions */
    int before = regions();
    for (int i = 0; i < 4000; i++) {
        char *q = anon(0, 4096);
        if (q == MAP_FAILED) {
            check("4000 small maps", 0);
            break;
        }
        q[0] = 1;
    }
    int after = regions();
    check("small maps merged", after - before < 20);

    /* MAP_GROWSDOWN: a fault just below takes the region down (a thread's
       stack, LTP's mmap18), not within 256 pages of a mapping below it
       (SIGSEGV); shared: EOPNOTSUPP */
    for (int blocked = 0; blocked < 2; blocked++) {
        pid_t c = fork();
        if (c == 0) {
            long P = 4096;
            size_t res = (256 + 64) * P;
            char *r = anon(0, res);
            munmap(r, res);
            char *top = r + res;
            char *g = mmap(top - P, P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_GROWSDOWN, -1, 0);
            if (g == MAP_FAILED)
                _exit(2);
            if (blocked && mmap(top - 64 * P, P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
                _exit(3);
            for (char *x = top - P; x >= top - 32 * P; x -= P)
                *(volatile char *)x = 1;        /* (down a page at a time, as a stack goes) */
            _exit(0);
        }
        int st;
        waitpid(c, &st, 0);
        if (!blocked)
            check("MAP_GROWSDOWN grows", WIFEXITED(st) && WEXITSTATUS(st) == 0);
        else
            check("MAP_GROWSDOWN stops 256 pages above the next", WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
    }
    errno = 0;
    check("MAP_GROWSDOWN shared: EOPNOTSUPP", mmap(0, 4096, PROT_READ, MAP_SHARED | MAP_ANONYMOUS | MAP_GROWSDOWN, -1, 0) ==
                                              MAP_FAILED && errno == EOPNOTSUPP);

    if (!bad)
        printf("maptest: ok\n");
    return bad;
}

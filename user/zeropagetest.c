/* zeropagetest: the shared zero page (a read fault on private anonymous
   memory maps one zeroed frame read-only, bc0baab) never becomes anyone's
   data: pages read before written each get their own frame when written,
   by every way of writing them (a store, the kernel's copy-out of a read,
   process_vm_writev, after mprotect, mremap, fork, MADV_DONTNEED), and a
   page read afterwards anywhere still reads zero */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#define NP 64
#define PG 4096
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("zeropagetest: FAIL "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static volatile unsigned long sink;
static unsigned char *fresh(void)
{
    unsigned char *p = mmap(0, NP * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); exit(1); }
    for (int i = 0; i < NP; i++)
        sink += p[i * PG + 17];         /* read first: the zero page */
    return p;
}
static void fill(unsigned char *p, int i, int tag) { memset(p + i * PG, (unsigned char)(i * 3 + tag), PG); }
static int own(unsigned char *p, int i, int tag)
{
    for (int k = 0; k < PG; k++)
        if (p[i * PG + k] != (unsigned char)(i * 3 + tag))
            return 0;
    return 1;
}
static int all_own(unsigned char *p, int tag)
{
    for (int i = 0; i < NP; i++)
        if (!own(p, i, tag))
            return 0;
    return 1;
}
static int zeros_still(void)
{
    unsigned char *q = fresh();
    int ok = 1;
    for (int k = 0; k < NP * PG && ok; k++)
        ok = q[k] == 0;
    munmap(q, NP * PG);
    return ok;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    /* a store into each */
    unsigned char *p = fresh();
    for (int i = 0; i < NP; i++) fill(p, i, 1);
    CHECK(all_own(p, 1), "stores: each page its own");
    CHECK(zeros_still(), "stores: zero still zero");

    /* the kernel's copy-out: read(2) from a pipe into each page */
    unsigned char *q = fresh();
    int fd[2];
    if (pipe(fd)) return 1;
    unsigned char buf[PG];
    for (int i = 0; i < NP; i++) {
        memset(buf, (unsigned char)(i * 3 + 2), PG);
        if (write(fd[1], buf, PG) != PG || read(fd[0], q + i * PG, PG) != PG) { CHECK(0, "pipe io"); break; }
    }
    CHECK(all_own(q, 2), "read(2) into zero-page pages: each its own");
    CHECK(zeros_still(), "read(2): zero still zero");
    /* one read across many such pages at once */
    unsigned char *r = fresh();
    unsigned char *big = malloc(NP * PG);
    for (int i = 0; i < NP; i++) memset(big + i * PG, (unsigned char)(i * 3 + 9), PG);
    pid_t w = fork();
    if (w == 0) { long left = NP * PG, o = 0; while (left > 0) { long n = write(fd[1], big + o, left); if (n <= 0) _exit(1); o += n; left -= n; } _exit(0); }
    long got = 0;
    while (got < NP * PG) { long n = read(fd[0], r + got, NP * PG - got); if (n <= 0) break; got += n; }
    waitpid(w, 0, 0);
    CHECK(got == NP * PG && all_own(r, 9), "large reads into zero-page pages: each its own");
    CHECK(zeros_still(), "large reads: zero still zero");

    /* process_vm_writev into another's pages */
    unsigned char *s = fresh();
    pid_t c;
    for (int i = 0; i < NP; i++) {
        memset(buf, (unsigned char)(i * 3 + 4), PG);
        struct iovec l = { buf, PG }, rv = { s + i * PG, PG };
        if (process_vm_writev(getpid(), &l, 1, &rv, 1, 0) != PG) { CHECK(0, "process_vm_writev: %d", errno); break; }
    }
    CHECK(all_own(s, 4), "process_vm_writev: each its own");
    CHECK(zeros_still(), "process_vm_writev: zero still zero");

    /* mprotect read-only then writable, then stores */
    unsigned char *t = fresh();
    mprotect(t, NP * PG, PROT_READ);
    for (int i = 0; i < NP; i++) sink += t[i * PG];
    mprotect(t, NP * PG, PROT_READ | PROT_WRITE);
    for (int i = 0; i < NP; i++) fill(t, i, 5);
    CHECK(all_own(t, 5), "mprotect: each its own");
    CHECK(zeros_still(), "mprotect: zero still zero");

    /* mremap moved, then stores */
    unsigned char *u = fresh();
    unsigned char *u2 = mremap(u, NP * PG, NP * PG * 2, MREMAP_MAYMOVE);
    CHECK(u2 != MAP_FAILED, "mremap");
    if (u2 != MAP_FAILED) {
        for (int i = 0; i < NP; i++) fill(u2, i, 6);
        CHECK(all_own(u2, 6), "mremap: each its own");
    }
    CHECK(zeros_still(), "mremap: zero still zero");

    /* fork: the child writes its pages, the parent writes its own */
    unsigned char *f = fresh();
    c = fork();
    if (c == 0) {
        for (int i = 0; i < NP; i++) fill(f, i, 7);
        _exit(all_own(f, 7) && zeros_still() ? 0 : 1);
    }
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "fork: the child's pages its own");
    int pz = 1;
    for (int k = 0; k < NP * PG && pz; k++) pz = f[k] == 0;
    CHECK(pz, "fork: the parent's pages still zero");
    for (int i = 0; i < NP; i++) fill(f, i, 8);
    CHECK(all_own(f, 8), "fork: the parent's pages its own");

    /* MADV_DONTNEED: written pages dropped read zero again, and are their own when written */
    madvise(f, NP * PG, MADV_DONTNEED);
    int z = 1;
    for (int k = 0; k < NP * PG && z; k++) z = f[k] == 0;
    CHECK(z, "MADV_DONTNEED: zero again");
    for (int i = 0; i < NP; i++) fill(f, i, 10);
    CHECK(all_own(f, 10), "MADV_DONTNEED: written again, each its own");
    CHECK(zeros_still(), "at the end: zero still zero");
    /* and every earlier set kept its data */
    CHECK(all_own(p, 1) && all_own(q, 2) && all_own(r, 9) && all_own(s, 4) && all_own(t, 5), "the earlier pages kept theirs");
    if (fails) return 1;
    printf("zeropagetest: ok\n");
    return 0;
}

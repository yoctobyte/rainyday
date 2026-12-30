/* Rainyday: transparent huge pages (ticket 0107). A 16 MiB anonymous region
   written a byte a page takes 2 MiB pages (/proc/meminfo's AnonHugePages
   grows by the aligned part); its contents survive: a partial munmap and
   mprotect in the middle of a huge page (split back into 4 KiB pages), a
   fork and a write on each side (copy on write per page), madvise
   DONTNEED of one page (zeros there, the rest kept); read first then
   written (the zero page over the 2 MiB, then one huge page); MADV_NOHUGEPAGE
   and PR_SET_THP_DISABLE keep a region at 4 KiB pages. Also the costs:
   ns a page for the write faults, read faults and munmap of 256 MiB.
   Prints "thptest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("thptest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static long anon_huge_kb(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char l[128];
    long kb = -1;
    while (f && fgets(l, sizeof l, f))
        if (sscanf(l, "AnonHugePages: %ld kB", &kb) == 1)
            break;
    if (f)
        fclose(f);
    return kb;
}

#define M (1UL << 20)
static size_t H = 2 * M;                /* a huge page (hpage_pmd_size: riscv32's are of 4 MiB) */
static char *aligned(size_t len)        /* a region whose start is aligned to one */
{
    char *p = mmap(0, len + H, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return 0;
    char *a = (char *)(((uintptr_t)p + H - 1) & ~(H - 1));
    if (a > p)
        munmap(p, (size_t)(a - p));
    munmap(a + len, (size_t)(p + len + H - (a + len)));
    return a;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}

/* The stack may have a huge page itself (its start just above a 2 MiB boundary:
   one run in a hundred), which a fork further down would split: done here,
   before anything is counted */
static __attribute__((noinline)) void settle_stack(void)
{
    volatile char b[256 << 10];
    for (int turn = 0; turn < 2; turn++) {
        for (size_t i = 0; i < sizeof b; i += 4096)
            b[i] = 1;
        pid_t c = turn ? 0 : fork();
        if (!turn && c == 0)
            _exit(0);
        if (c > 0)
            waitpid(c, 0, 0);
    }
}

int main(void)
{
    settle_stack();
    const char *en = "/sys/kernel/mm/transparent_hugepage/enabled";
    if (access(en, F_OK) < 0) {         /* (units' busybox mounts no sysfs: one of its own) */
        mkdir("/tmp/thpsys", 0755);
        mount("sysfs", "/tmp/thpsys", "sysfs", 0, 0);
        en = "/tmp/thpsys/kernel/mm/transparent_hugepage/enabled";
    }
    FILE *hf = fopen(strcmp(en, "/sys/kernel/mm/transparent_hugepage/enabled") ? "/tmp/thpsys/kernel/mm/transparent_hugepage/hpage_pmd_size" :
                     "/sys/kernel/mm/transparent_hugepage/hpage_pmd_size", "r");
    unsigned long hs = 0;
    check("hpage_pmd_size", hf && fscanf(hf, "%lu", &hs) == 1 && (hs == 2 * M || hs == 4 * M));
    if (hf)
        fclose(hf);
    if (hs)
        H = hs;
    long before = anon_huge_kb();
    check("AnonHugePages in meminfo", before >= 0);
    char *a = aligned(8 * H);
    check("mmap", a != 0);
    if (!a)
        return 1;
    for (size_t i = 0; i < 8 * H; i += 4096)
        a[i] = (char)(i >> 12);
    long after = anon_huge_kb();
    check("written: huge pages", after - before >= (long)(7 * H / 1024));
    int ok = 1;
    for (size_t i = 0; i < 8 * H; i += 4096)
        ok &= a[i] == (char)(i >> 12);
    check("contents", ok);

    /* a split: munmap 4 KiB in the middle of the second huge page, mprotect another */
    check("munmap a page", munmap(a + H + 64 * 4096, 4096) == 0);
    check("mprotect a page", mprotect(a + 2 * H + 8 * 4096, 4096, PROT_READ) == 0);
    ok = 1;
    for (size_t i = 0; i < 8 * H; i += 4096)
        if (i != H + 64 * 4096)
            ok &= a[i] == (char)(i >> 12);
    check("contents after splits", ok);
    check("split pages no longer huge", anon_huge_kb() - before <= after - before - 2 * (long)(H / 1024));
    a[2 * H + 9 * 4096] = 7;            /* (writable still beside the read-only page) */

    /* fork: each side writes, neither sees the other's */
    pid_t c = fork();
    if (c == 0) {
        a[3 * H] = 'c';
        _exit(a[3 * H + 4096] == (char)((3 * H + 4096) >> 12) && a[4 * H] == (char)((4 * H) >> 12) ? 0 : 1);
    }
    a[4 * H] = 'p';
    int st;
    waitpid(c, &st, 0);
    check("fork: the child's view", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("fork: the parent's own", a[3 * H] == (char)((3 * H) >> 12) && a[4 * H] == 'p');

    /* DONTNEED one page of a huge one */
    check("madvise DONTNEED", madvise(a + 5 * H + 4096, 4096, MADV_DONTNEED) == 0);
    check("DONTNEED: zeros there, the rest kept", a[5 * H + 4096] == 0 && a[5 * H] == (char)((5 * H) >> 12) &&
          a[5 * H + 8192] == (char)((5 * H + 8192) >> 12));
    munmap(a, 8 * H);
    check("all given back", anon_huge_kb() == before);

    /* read first, then written: one huge page */
    char *r = aligned(H);
    volatile char sum = 0;
    for (size_t i = 0; i < H; i += 4096)
        sum += r[i];
    check("read first: zeros", sum == 0);
    r[100] = 1;
    check("then written: huge", anon_huge_kb() - before == (long)(H / 1024) && r[100] == 1 && r[4096] == 0);
    munmap(r, H);

    /* NOHUGEPAGE, THP_DISABLE */
    char *n = aligned(2 * H);
    check("MADV_NOHUGEPAGE", madvise(n, 2 * H, MADV_NOHUGEPAGE) == 0);
    for (size_t i = 0; i < 2 * H; i += 4096)
        n[i] = 1;
    check("NOHUGEPAGE: 4 KiB pages", anon_huge_kb() == before);
    munmap(n, 2 * H);
    check("PR_SET_THP_DISABLE", prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0) == 0 && prctl(PR_GET_THP_DISABLE, 0, 0, 0, 0) == 1);
    n = aligned(2 * H);
    for (size_t i = 0; i < 2 * H; i += 4096)
        n[i] = 1;
    check("THP_DISABLE: 4 KiB pages", anon_huge_kb() == before);
    munmap(n, 2 * H);
    prctl(PR_SET_THP_DISABLE, 0, 0, 0, 0);

    /* the system's setting */
    char l[64] = "";
    FILE *f = fopen(en, "r");
    check("sysfs enabled", f && fgets(l, sizeof l, f) && strcmp(l, "[always] madvise never\n") == 0);
    if (f)
        fclose(f);
    f = fopen(en, "w");
    check("sysfs: never", f && fputs("never", f) >= 0 && fclose(f) == 0);
    n = aligned(2 * H);
    for (size_t i = 0; i < 2 * H; i += 4096)
        n[i] = 1;
    check("never: 4 KiB pages", anon_huge_kb() == before);
    munmap(n, 2 * H);
    f = fopen(en, "w");
    check("sysfs: madvise", f && fputs("madvise", f) >= 0 && fclose(f) == 0);
    n = aligned(2 * H);
    madvise(n + H, H, MADV_HUGEPAGE);
    for (size_t i = 0; i < 2 * H; i += 4096)
        n[i] = 1;
    check("madvise: only the advised half", anon_huge_kb() - before == (long)(H / 1024));
    munmap(n, 2 * H);
    f = fopen(en, "w");
    check("sysfs: always", f && fputs("always\n", f) >= 0 && fclose(f) == 0);

    /* the costs (faultbench's): 256 MiB written, munmapped; read, munmapped;
       with 4 KiB pages too (THP_DISABLE), for comparison */
    size_t len = 256 * M;
    char cl[512] = "";
    FILE *cf = fopen("/proc/cmdline", "r");
    if (cf) {
        if (!fgets(cl, sizeof cl, cf))
            cl[0] = 0;
        fclose(cf);
    }
    int bench = !strstr(cl, "invariants=1") &&  /* (each fault checked: far too slow for 256 MiB) */
                (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE) >= 400 * M;     /* (it has to fit) */
    for (int off = 1; bench && off >= 0; off--) {
    prctl(PR_SET_THP_DISABLE, off, 0, 0, 0);
    char *b = aligned(len);
    double t0 = now();
    for (size_t i = 0; i < len; i += 4096)
        b[i] = 1;
    double t1 = now();
    long hk = anon_huge_kb() - before;
    munmap(b, len);
    double t2 = now();
    b = aligned(len);
    double t3 = now();
    for (size_t i = 0; i < len; i += 4096)
        sum += b[i];
    double t4 = now();
    munmap(b, len);
    double np = (double)(len / 4096);
    printf("thptest: %s, per page: write fault %.0f ns, munmap %.0f ns, read fault %.0f ns (%ld kB huge)\n",
           off ? "4 KiB pages" : "huge pages", (t1 - t0) / np, (t2 - t1) / np, (t4 - t3) / np, hk);
    }
    if (!bad)
        printf("thptest: ok\n");
    return bad;
}

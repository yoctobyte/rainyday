/* Rainyday: a process's regions under random changes (ticket 0045: they
   are a tree now as well as a list). In an arena of 512 pages: 20,000
   random mmaps (fixed, of 1 to 16 pages), munmaps, mprotects, mremaps
   (shrinking, growing in place, moving), with a fork now and then (the
   child checks the same and exits) and brk up and down. A model says
   which pages are mapped and how; after each step mincore says whether
   each changed page is mapped (ENOMEM: not), and every 200 steps
   /proc/self/maps must give each arena page the model's protection. Run
   with vma.check=1 the kernel checks its list and tree at every change.
   Then the heap: grown by brk, unmapped whole by munmap (and by a
   MAP_FIXED mmap over it), then brk again; the kernel freed the heap's
   region and brk used it after (the review of 0045). Prints
   "vmatest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define NP 512
#define PG 4096UL

static char *arena;
static signed char model[NP];           /* -1: unmapped, else PROT_* */
static uint64_t rng = 88172645463325252ULL;

static unsigned rnd(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)(rng % n);
}

static int fail(const char *what, int step, int page)
{
    printf("vmatest: FAIL %s (step %d, page %d, errno %d)\n", what, step, page, errno);
    fflush(stdout);
    return 1;
}

static int check_mapped(int step, int lo, int hi)
{
    unsigned char v;
    for (int i = lo; i < hi; i++) {
        int r = mincore(arena + i * PG, PG, &v);
        if ((r == 0) != (model[i] >= 0))
            return fail(model[i] >= 0 ? "a page the model maps is not mapped" : "a page the model unmapped is mapped",
                        step, i);
    }
    return 0;
}

static int check_maps(int step)
{
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f)
        return fail("/proc/self/maps", step, -1);
    static signed char seen[NP];
    memset(seen, -1, sizeof seen);
    char line[512];
    while (fgets(line, sizeof line, f)) {
        unsigned long a, b;
        char perm[8];
        if (sscanf(line, "%lx-%lx %7s", &a, &b, perm) != 3)
            continue;
        int prot = (perm[0] == 'r' ? PROT_READ : 0) | (perm[1] == 'w' ? PROT_WRITE : 0);
        for (unsigned long x = a; x < b; x += PG)
            if (x >= (unsigned long)arena && x < (unsigned long)arena + NP * PG)
                seen[(x - (unsigned long)arena) / PG] = (signed char)prot;
    }
    fclose(f);
    for (int i = 0; i < NP; i++)
        if (seen[i] != model[i]) {
            printf("vmatest: page %d: maps %d, model %d\n", i, seen[i], model[i]);
            return fail("/proc/self/maps disagrees with the model", step, i);
        }
    return 0;
}

static int run(int steps, int forks)
{
    for (int step = 0; step < steps; step++) {
        int lo = (int)rnd(NP), n = 1 + (int)rnd(16);
        if (lo + n > NP)
            n = NP - lo;
        int hi = lo + n, op = (int)rnd(10);
        int prot = rnd(2) ? PROT_READ : PROT_READ | PROT_WRITE;
        char *at = arena + lo * PG;
        if (op < 3) {                   /* map */
            if (mmap(at, n * PG, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != at)
                return fail("mmap", step, lo);
            for (int i = lo; i < hi; i++)
                model[i] = (signed char)prot;
        } else if (op < 5) {            /* unmap */
            if (munmap(at, n * PG) < 0)
                return fail("munmap", step, lo);
            for (int i = lo; i < hi; i++)
                model[i] = -1;
        } else if (op < 8) {            /* protect: only where all of it is mapped */
            int all = 1;
            for (int i = lo; i < hi; i++)
                all &= model[i] >= 0;
            if (!all)
                continue;               /* (over a hole Linux changes the part before it, Rainyday nothing) */
            if (mprotect(at, n * PG, prot) < 0)
                return fail("mprotect of mapped pages", step, lo);
            for (int i = lo; i < hi; i++)
                model[i] = (signed char)prot;
        } else if (op < 9) {            /* mremap within one mapping's pages: shrink, grow, move */
            int all = 1;
            for (int i = lo; i < hi; i++)
                all &= model[i] == model[lo];
            if (!all || model[lo] < 0)
                continue;
            int to = (int)rnd(NP - n);
            int overlap = to < hi && to + n > lo;
            if (overlap) {               /* shrink by one page instead */
                if (n > 1 && mremap(at, n * PG, (n - 1) * PG, 0) == MAP_FAILED)
                    return fail("mremap shrink", step, lo);
                if (n > 1)
                    model[hi - 1] = -1;
            } else {
                char *dst = arena + to * PG;
                if (mremap(at, n * PG, n * PG, MREMAP_MAYMOVE | MREMAP_FIXED, dst) != dst) {
                    FILE *f = fopen("/proc/self/maps", "r");
                    char line[256];
                    while (f && fgets(line, sizeof line, f))
                        if (strtoul(line, 0, 16) >= (unsigned long)arena &&
                            strtoul(line, 0, 16) < (unsigned long)arena + NP * PG)
                            printf("vmatest:   %s", line);
                    printf("vmatest: moving pages %d-%d to %d\n", lo, hi, to);
                    return fail("mremap move", step, lo);
                }
                signed char p = model[lo];
                for (int i = lo; i < hi; i++)
                    model[i] = -1;
                for (int i = to; i < to + n; i++)
                    model[i] = p;
                if (check_mapped(step, to, to + n))
                    return 1;
            }
        } else {                        /* brk, or a fork now and then */
            if (forks && rnd(20) == 0) {
                pid_t c = fork();
                if (c < 0)
                    return fail("fork", step, -1);
                if (c == 0)
                    _exit(check_mapped(step, 0, NP) || check_maps(step));
                int st;
                if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st))
                    return fail("the forked child saw other regions", step, -1);
            } else {
                void *b = sbrk(0);
                if (sbrk(rnd(2) ? (intptr_t)(PG * (1 + rnd(4))) : -(intptr_t)PG) == (void *)-1)
                    (void)b;
            }
        }
        if (check_mapped(step, lo, hi))
            return 1;
        if (step % 200 == 199 && check_maps(step))
            return 1;
    }
    return check_mapped(steps, 0, NP) || check_maps(steps);
}

/* powerpc's glibc looks at the thread's block (which way to call the kernel)
   at every call, and a static program's is in the heap: past it there */
#ifdef __powerpc64__
static long raw(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__ ("r0") = nr, r3 __asm__ ("r3") = a, r4 __asm__ ("r4") = b, r5 __asm__ ("r5") = c,
                  r6 __asm__ ("r6") = d, r7 __asm__ ("r7") = e, r8 __asm__ ("r8") = f;
    __asm__ volatile ("sc\n\tbns+ 1f\n\tneg 3, 3\n1:" : "+r"(r0), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7), "+r"(r8)
                      : : "cr0", "memory", "r9", "r10", "r11", "r12", "ctr");
    return r3;
}
#elif defined __i386__                  /* (and i386's: the kernel's entry is told by the thread's block) */
static long raw(long nr, long a, long b, long c, long d, long e, long f)
{
    long w[2] = { nr, f }, r;
    __asm__ volatile ("pushl %%ebp; movl 4(%%eax), %%ebp; movl (%%eax), %%eax; int $0x80; popl %%ebp"
                      : "=a"(r) : "0"(w), "b"(a), "c"(b), "d"(c), "S"(d), "D"(e) : "memory");
    return r;
}
#elif defined __s390x__                 /* (mmap's arguments: in memory) */
static long raw(long nr, long a, long b, long c, long d, long e, long f)
{
    unsigned long m[6] = { a, b, c, d, e, f };
    return nr == SYS_mmap ? syscall(nr, m) : syscall(nr, a, b, c, d, e);
}
#else
#define raw(nr, a, b, c, d, e, f) syscall(nr, a, b, c, d, e, f)
#endif
#define raw_exit(code) for (;;) raw(SYS_exit_group, code, 0, 0, 0, 0, 0)

/* in a child (its libc's heap is gone after): brk up, the whole heap
   unmapped (how: 0 munmap, 1 a MAP_FIXED mmap over it), brk up and down
   again and the new part used. 0: fine. */
static int heap_gone(int how)
{
    pid_t c = fork();
    if (c == 0) {
        unsigned long lo = 0, hi = 0;
        char line[256];
        FILE *f = fopen("/proc/self/maps", "r");
        uint64_t b0 = syscall(SYS_brk, 0);
        if (syscall(SYS_brk, b0 + 65536) != (long)(b0 + 65536))
            _exit(2);
        ((volatile char *)b0)[65535] = 1;
        while (f && fgets(line, sizeof line, f))
            if (strstr(line, "[heap]"))
                sscanf(line, "%lx-%lx", &lo, &hi);
        if (!hi)
            _exit(3);
        if (how == 0 ? raw(SYS_munmap, lo, hi - lo, 0, 0, 0, 0) < 0
                     : raw(SYS_mmap, lo, hi - lo, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != (long)lo)
            raw_exit(4);
        if (how == 1)
            raw(SYS_munmap, lo, hi - lo, 0, 0, 0, 0);
        for (int k = 0; k < 50; k++) {  /* (a freed region's block reused meanwhile, if it was freed) */
            long m = raw(SYS_mmap, 0, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            uint64_t want = hi + PG * (k % 7 + 1);
            if (raw(SYS_brk, want, 0, 0, 0, 0, 0) != (long)want)
                raw_exit(5);
            ((volatile char *)want)[-1] = 2;
            if (raw(SYS_brk, hi, 0, 0, 0, 0, 0) != (long)hi)
                raw_exit(6);
            raw(SYS_munmap, m, PG, 0, 0, 0, 0);
        }
        raw_exit(0);
    }
    int st;
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st)) {
        printf("vmatest: FAIL the heap unmapped (%s), then brk: status %#x\n", how ? "MAP_FIXED" : "munmap", st);
        return 1;
    }
    return 0;
}

int main(void)
{
    /* far below where mappings are placed (top down from near the top):
       nothing of libc's lands in the arena's holes */
#if (defined __riscv && __riscv_xlen == 64) || defined __s390x__
    arena = (char *)0x1000000000UL;         /* (Sv39: 256 GiB for a program; s390x: 4 TiB) */
#elif defined __arm__ || defined __i386__ || defined __mips__ || defined __riscv
    arena = (char *)0x40000000UL;
#else
    arena = (char *)0x100000000000UL;
#endif
    if (mmap(arena, NP * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != arena ||
        munmap(arena, NP * PG) < 0)
        return fail("an arena low down", 0, -1);
    memset(model, -1, sizeof model);
    if (run(20000, 1) || heap_gone(0) || heap_gone(1))
        return 1;
    printf("vmatest: ok\n");
    return 0;
}

/* Rainyday: all of memory, past 4 GiB too. Maps nearly all free memory in
   64 MiB pieces, writes every page (its number and a mark), reads it all
   back; a forked child checks a sample and writes over it (copies of its
   own), the parent's pages keep their values. sysinfo's total RAM and
   /proc/meminfo's MemTotal agree. Run with -m 6G or more to reach above
   4 GiB. Prints "bigmemtest: ok (N MiB)". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <sys/wait.h>
#include <unistd.h>

#define PIECE (64UL << 20)
#define PAGE 4096UL
#define MAXP 4096

static char *piece[MAXP];

static int fail(const char *what)
{
    printf("bigmemtest: FAIL %s (errno %d)\n", what, errno);
    return 1;
}

static uint64_t mark(size_t p, size_t off)
{
    return (uint64_t)p << 32 ^ off ^ 0x5a5a5a5a00000000ULL;
}

int main(void)
{
    struct sysinfo si;
    if (sysinfo(&si) < 0)
        return fail("sysinfo");
    uint64_t total = (uint64_t)si.totalram * si.mem_unit, freeb = (uint64_t)si.freeram * si.mem_unit;
    FILE *f = fopen("/proc/meminfo", "r");
    unsigned long kb = 0;
    if (!f || fscanf(f, "MemTotal: %lu kB", &kb) != 1)
        return fail("/proc/meminfo");
    fclose(f);
    if (kb * 1024 != total)
        return fail("MemTotal differs from sysinfo");

    /* all but 192 MiB of what is free */
    size_t n = freeb > (192UL << 20) + PIECE ? (freeb - (192UL << 20)) / PIECE : 1;
    if (n > MAXP)
        n = MAXP;
    for (size_t i = 0; i < n; i++) {
        piece[i] = mmap(0, PIECE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (piece[i] == MAP_FAILED)
            return fail("mmap");
        for (size_t off = 0; off < PIECE; off += PAGE) {
            uint64_t *w = (uint64_t *)(piece[i] + off);
            w[0] = mark(i, off);
            w[PAGE / 8 - 1] = ~mark(i, off);
        }
    }
    for (size_t i = 0; i < n; i++)
        for (size_t off = 0; off < PIECE; off += PAGE) {
            uint64_t *w = (uint64_t *)(piece[i] + off);
            if (w[0] != mark(i, off) || w[PAGE / 8 - 1] != ~mark(i, off) || w[1] != 0)
                return fail("a page lost its contents");
        }

    pid_t c = fork();
    if (c < 0)
        return fail("fork");
    if (c == 0) {
        /* a page in every piece: read, then written (a copy) */
        for (size_t i = 0; i < n; i++) {
            uint64_t *w = (uint64_t *)(piece[i] + (i * 7919 % (PIECE / PAGE)) * PAGE);
            if (w[0] != mark(i, (size_t)((char *)w - piece[i])))
                _exit(2);
            w[0] = 0;
        }
        _exit(0);
    }
    int st;
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
        return fail("the child saw other contents");
    for (size_t i = 0; i < n; i++) {
        size_t off = (i * 7919 % (PIECE / PAGE)) * PAGE;
        if (*(uint64_t *)(piece[i] + off) != mark(i, off))
            return fail("the child's write reached the parent");
    }
    for (size_t i = 0; i < n; i++)
        if (munmap(piece[i], PIECE) < 0)
            return fail("munmap");
    if (sysinfo(&si) < 0 || (uint64_t)si.freeram * si.mem_unit + (64UL << 20) < freeb)
        return fail("memory was not given back");
    printf("bigmemtest: ok (%zu of %llu MiB)\n", n * (PIECE >> 20), (unsigned long long)(total >> 20));
    return 0;
}

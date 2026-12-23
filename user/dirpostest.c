/* A directory's place (getdents, lseek) stays good while its entries go:
   what rm -r does, reading a part, unlinking it and reading on.
     dirpostest [DIR]      (default: the current directory; passes on Linux) */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define N 1500
static int bad;
static unsigned char seen[N];

#define CHECK(c, ...) do { if (!(c)) { printf("dirpostest: " __VA_ARGS__); printf("  FAIL\n"); bad = 1; } } while (0)

struct ent { unsigned long long ino; long long off; unsigned short len; unsigned char type; char name[]; };

static void fill(int from, int to)
{
    char n[80];
    for (int i = from; i < to; i++) {
        snprintf(n, sizeof n, "f%d-%.*s", i, i % 40, "a_name_of_some_length,_not_always_the_same");
        int fd = open(n, O_CREAT | O_WRONLY, 0600);
        CHECK(fd >= 0, "open %s: %s", n, strerror(errno));
        close(fd);
    }
}

/* one read of fd: every name once more in seen; unlinked when del says so (1 all, 2 every other) */
static int part(int fd, size_t size, int del)
{
    static char b[65536] __attribute__((aligned(8)));
    long r = syscall(SYS_getdents64, fd, b, size);
    CHECK(r >= 0, "getdents64: %s", strerror(errno));
    int k = 0;
    for (long p = 0; p < r; p += ((struct ent *)(b + p))->len) {
        struct ent *e = (struct ent *)(b + p);
        if (e->name[0] != 'f')
            continue;
        int i = atoi(e->name + 1);
        if (i < N)
            seen[i]++;
        if (del == 1 || (del == 2 && k % 2))
            CHECK(unlink(e->name) == 0, "unlink %s: %s", e->name, strerror(errno));
        k++;
    }
    return r > 0 ? 1 : 0;
}

static void all_seen(const char *what)
{
    int none = 0, twice = 0;
    for (int i = 0; i < N; i++)
        none += seen[i] == 0, twice += seen[i] > 1;
    CHECK(!none && !twice, "%s: %d of %d names never given, %d twice", what, none, N, twice);
    memset(seen, 0, sizeof seen);
}

int main(int argc, char **argv)
{
    static const size_t sizes[] = { 600, 2048, 32768 };
    if (argc > 1 && chdir(argv[1]) < 0)
        return perror(argv[1]), 1;
    for (int s = 0; s < 3; s++)
        for (int del = 1; del <= 2; del++) {
            CHECK(mkdir("dirpos.d", 0700) == 0 && chdir("dirpos.d") == 0, "mkdir: %s", strerror(errno));
            fill(0, N);
            int fd = open(".", O_RDONLY | O_DIRECTORY);
            while (part(fd, sizes[s], del))
                ;
            char what[60];
            snprintf(what, sizeof what, "%s, %zu bytes a read", del == 1 ? "all unlinked" : "half unlinked", sizes[s]);
            all_seen(what);
            lseek(fd, 0, SEEK_SET);
            while (part(fd, 32768, 1))
                ;
            close(fd);
            CHECK(chdir("..") == 0 && rmdir("dirpos.d") == 0, "%s: rmdir: %s", what, strerror(errno));
            memset(seen, 0, sizeof seen);
        }
    /* telldir and seekdir; one listing not disturbed by another that unlinks */
    mkdir("dirpos.d", 0700);
    if (chdir("dirpos.d") < 0)
        return 1;
    fill(0, N);
    DIR *d = opendir(".");
    struct dirent *e;
    for (int i = 0; i < 700; i++)
        readdir(d);
    long at = telldir(d);
    char next[256];
    e = readdir(d);
    snprintf(next, sizeof next, "%s", e ? e->d_name : "");
    for (int i = 0; i < 500; i++)
        readdir(d);
    seekdir(d, at);
    e = readdir(d);
    CHECK(e && next[0] && strcmp(e->d_name, next) == 0, "seekdir: %s, not %s", e ? e->d_name : "nothing", next);
    closedir(d);
    int a = open(".", O_RDONLY | O_DIRECTORY), b = open(".", O_RDONLY | O_DIRECTORY);
    part(a, 4096, 1);
    while (part(b, 4096, 0))
        ;
    for (int i = 0; i < N; i++)                 /* (b: what a left, once) */
        CHECK(seen[i] == 1, "a second listing: f%d given %d times", i, seen[i]);
    memset(seen, 0, sizeof seen);
    lseek(a, 0, SEEK_SET);
    /* a place from nowhere: anything but a crash */
    for (long off = 3; off > 0 && off < 1L << 40; off = off * 3 + 1) {
        lseek(b, off, SEEK_SET);
        char buf[4096];
        syscall(SYS_getdents64, b, buf, sizeof buf);
    }
    /* files made while it is read: the listing still ends */
    int rounds = 0;
    for (int i = N; rounds < 2000 && part(a, 2048, 1); rounds++, i += 3)
        fill(i, i + 3);
    CHECK(rounds < 2000, "files made meanwhile: the listing does not end");
    lseek(a, 0, SEEK_SET);
    while (part(a, 32768, 1))
        ;
    CHECK(chdir("..") == 0 && rmdir("dirpos.d") == 0, "the last rmdir: %s", strerror(errno));
    puts(bad ? "dirpostest: FAIL" : "dirpostest: ok");
    return bad;
}

/* Rainyday: memory mappings. mremap (shrink, grow in place, move with the data,
   a fixed destination); file mappings in DIR (default /tmp): a shared one's
   writes reach the file and read() sees them, a private one's do not, a
   mapping outlives the file's name; anonymous shared memory across fork;
   memfd_create (a file in no directory, shared through a mapping and fork).
   Prints "memtest: ok".   memtest [DIR] */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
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

static int file_maps(const char *dir)
{
    char path[256];
    snprintf(path, sizeof path, "%s/memtest.map", dir);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return fail("open");
    char buf[3 * 4096];
    memset(buf, 'f', sizeof buf);
    if (write(fd, buf, sizeof buf) != (ssize_t)sizeof buf)
        return fail("write");

    char *sh = mmap(0, sizeof buf, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    char *pv = mmap(0, sizeof buf, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 4096);
    if (sh == MAP_FAILED || pv == MAP_FAILED)
        return fail("mmap file");
    if (!filled(sh, sizeof buf, 'f') || !filled(pv, 2 * 4096, 'f'))
        return fail("mapped contents");
    memcpy(sh + 100, "SHARED", 6);              /* reaches the file */
    memcpy(pv + 200, "PRIVATE", 7);             /* does not (offset 4096+200) */
    char got[8] = {0};
    if (pread(fd, got, 6, 100) != 6 || memcmp(got, "SHARED", 6) != 0)
        return fail("read after a shared write");
    if (pread(fd, got, 7, 4096 + 200) != 7 || memcmp(got, "fffffff", 7) != 0)
        return fail("a private write reached the file");
    if (sh[4096 + 200] != 'f')
        return fail("a private write reached a shared mapping");
    if (pwrite(fd, "W", 1, 300) != 1 || sh[300] != 'W')
        return fail("write() not seen through the mapping");
    if (msync(sh, sizeof buf, MS_SYNC) < 0)
        return fail("msync");

    /* a mapping keeps the file after its name and descriptor are gone */
    close(fd);
    unlink(path);
    if (sh[100] != 'S' || !filled(sh + 4096, 4096, 'f'))
        return fail("mapping after unlink");
    munmap(sh, sizeof buf);
    munmap(pv, sizeof buf);

    /* the page cache across processes: a child's shared write, seen here */
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, 4096) < 0)
        return fail("ftruncate");
    char *m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    pid_t pid = fork();
    if (pid == 0) {
        char *c = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        memcpy(c, "child", 5);
        _exit(0);
    }
    waitpid(pid, 0, 0);
    if (memcmp(m, "child", 5) != 0)
        return fail("another process's shared write");
    munmap(m, 4096);
    close(fd);
    unlink(path);

    /* left behind for the caller: text written only through a mapping */
    snprintf(path, sizeof path, "%s/memtest.keep", dir);
    static const char text[] = "written through a mapping\n";
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, sizeof text - 1) < 0)
        return fail("keep file");
    m = mmap(0, sizeof text - 1, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    memcpy(m, text, sizeof text - 1);
    munmap(m, sizeof text - 1);
    return 0;
}

int main(int argc, char **argv)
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
    /* anonymous shared memory stays shared across fork */
    int *counter = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    *counter = 1;
    pid_t pid = fork();
    if (pid == 0) {
        *counter = 42;
        _exit(0);
    }
    waitpid(pid, 0, 0);
    if (*counter != 42)
        return fail("MAP_SHARED|MAP_ANONYMOUS across fork");

    if (file_maps(argc > 1 ? argv[1] : "/tmp"))
        return 1;

    /* memfd */
    int m = memfd_create("rainyday-test", MFD_CLOEXEC);
    if (m < 0 || ftruncate(m, 8192) != 0 || write(m, "memfd", 5) != 5)
        return fail("memfd_create, ftruncate, write");
    char *mp = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
    if (mp == MAP_FAILED || memcmp(mp, "memfd", 5) != 0)
        return fail("memfd mapped");
    pid_t kid = fork();
    if (kid == 0) {
        memcpy(mp + 4096, "child", 6);
        _exit(0);
    }
    waitpid(kid, 0, 0);
    char got[8] = "";
    if (pread(m, got, 6, 4096) != 6 || strcmp(got, "child") != 0)
        return fail("memfd shared with a child");
    char link[64] = "", path[32];
    snprintf(path, sizeof path, "/proc/self/fd/%d", m);
    if (readlink(path, link, sizeof link - 1) < 0 || strcmp(link, "/memfd:rainyday-test (deleted)") != 0)
        return fail("memfd's name");
    if (fcntl(m, F_GETFD) != FD_CLOEXEC)
        return fail("MFD_CLOEXEC");
    if (memfd_create("x", 0x1000) != -1 || errno != EINVAL)
        return fail("memfd bad flags");
    munmap(mp, 8192);
    close(m);
    printf("memtest: ok\n");
    return 0;
}

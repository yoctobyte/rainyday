/* shmemtest: /proc/meminfo's Shmem (and sysinfo's sharedram) is what RAM
   files hold: a tmpfs file, a memfd, shared anonymous memory, SysV shared
   memory, 8 MiB of each: there once written, in Cached too, not in
   MemAvailable; half gone by a hole; gone with the file. A private mapping
   and a file made large but not written do not count. Runs on Linux too.
   Prints "shmemtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <unistd.h>

#define KB 8192L
#define LEN ((size_t)KB << 10)
#define SLACK 1500L                     /* (what else goes on meanwhile) */

static int bad;

static void check(const char *who, const char *what, int ok, long got)
{
    if (!ok) {
        printf("shmemtest: FAIL %s: %s (%ld kB, errno %d)\n", who, what, got, errno);
        bad = 1;
    }
}

static long info(const char *key)
{
    static char b[8192];
    int fd = open("/proc/meminfo", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : 0;
    if (fd >= 0)
        close(fd);
    b[n > 0 ? n : 0] = 0;
    char *p = strstr(b, key);
    return p ? atol(p + strlen(key)) : -1;
}

static int within(long a, long b, long by)
{
    return a - b < by && b - a < by;
}

static int near(long a, long b)
{
    return within(a, b, SLACK);
}

static long shmem, cached, avail;

static void before(void)
{
    shmem = info("\nShmem:"), cached = info("\nCached:"), avail = info("MemAvailable:");
}

static void there(const char *who, long kb)
{
    long s = info("\nShmem:") - shmem, c = info("\nCached:") - cached, a = avail - info("MemAvailable:");
    check(who, "in Shmem", near(s, kb), s);
    check(who, "in Cached", near(c, kb), c);
    for (int i = 0; i < 30 && !within(a, kb, SLACK); i++) {      /* (Linux adds its counters up once a second) */
        usleep(100000);
        a = avail - info("MemAvailable:");
    }
    check(who, "not available", within(a, kb, SLACK), a);
    struct sysinfo si;
    sysinfo(&si);
    long total = (long)((unsigned long long)si.sharedram * si.mem_unit >> 10);
    check(who, "sysinfo's sharedram", near(total, info("\nShmem:")), total);
}

static void by_fd(const char *who, int fd)
{
    before();
    check(who, "made", fd >= 0 && ftruncate(fd, (off_t)LEN) == 0, fd);
    there(who, 0);
    char *m = mmap(0, LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(who, "mapped", m != MAP_FAILED, 0);
    if (m == MAP_FAILED)
        return;
    memset(m, 1, LEN / 2);              /* (one half by the mapping, the other by write) */
    check(who, "written", pwrite(fd, m, LEN / 2, (off_t)LEN / 2) == (ssize_t)(LEN / 2), 0);
    there(who, KB);
    munmap(m, LEN);
    there(who, KB);
    check(who, "a hole", fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, (off_t)LEN / 2) == 0, 0);
    there(who, KB / 2);
    close(fd);
}

int main(void)
{
    /* (the huge page of zeros that memory only read shares, 2 or 4 MiB, is made once: before anything is measured) */
    volatile char *z = mmap(0, 2 * LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (size_t i = 0; i < 2 * LEN; i += 4096)
        (void)z[i];
    munmap((void *)z, 2 * LEN);
    mkdir("/tmp/shmemt", 0755);
    int own = mount("t", "/tmp/shmemt", "tmpfs", 0, 0) == 0;
    if (own) {
        by_fd("a tmpfs file", open("/tmp/shmemt/f", O_CREAT | O_RDWR, 0600));
        there("a tmpfs file, closed", KB / 2);
        unlink("/tmp/shmemt/f");
        there("a tmpfs file, deleted", 0);
        int fd = open("/tmp/shmemt/g", O_CREAT | O_RDWR, 0600);
        char *b = calloc(1, LEN);
        check("a tmpfs", "written", b && write(fd, b, LEN) == (ssize_t)LEN, 0);
        free(b);
        close(fd);
        there("a tmpfs", KB);
        check("a tmpfs", "unmounted", umount("/tmp/shmemt") == 0, 0);
        there("a tmpfs, unmounted", 0);
    }
    rmdir("/tmp/shmemt");
    by_fd("a memfd", memfd_create("shmemt", 0));
    there("a memfd, closed", 0);

    before();
    char *m = mmap(0, LEN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    memset(m, 1, LEN);
    there("shared memory", KB);
    munmap(m, LEN);
    there("shared memory, unmapped", 0);

    before();
    int id = shmget(IPC_PRIVATE, LEN, IPC_CREAT | 0600);
    char *s = shmat(id, 0, 0);
    check("SysV", "attached", id >= 0 && s != (char *)-1, 0);
    if (s != (char *)-1) {
        memset(s, 1, LEN);
        there("SysV", KB);
        shmctl(id, IPC_RMID, 0);
        shmdt(s);
        there("SysV, gone", 0);
    }

    before();
    m = mmap(0, LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(m, 1, LEN);
    long g = info("\nShmem:") - shmem;
    check("private memory", "not counted", near(g, 0), g);
    if (!bad)
        printf("shmemtest: ok\n");
    return bad;
}

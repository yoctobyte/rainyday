/* Rainyday: file offsets near and past the largest a file may have
   (ticket 0163, integer overflow in sizes and offsets). pwrite at a
   "negative" offset used to reach the RAM file system's write with an
   offset whose end wrapped round: the page array indexed far past its
   end, a kernel write anywhere. Each is refused now, as Linux does:
     - pread/pwrite at a negative offset: EINVAL
     - lseek past INT64_MAX, a write whose end passes it: EINVAL
     - copy_file_range: trimmed to INT64_MAX; to a negative offset EINVAL
     - sendfile from a negative offset: EINVAL
     - mmap of a file range that wraps: EOVERFLOW
   and the file is unchanged afterwards. Prints "lfsofftest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("lfsofftest: FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

#ifdef __arm__                          /* (a pair of registers, from an even one) */
#define OFF(o) 0L, (long)(o), (long)((long long)(o) >> 32)
#elif defined __mips__                   /* (as ARM; the high word first) */
#define OFF(o) 0L, (long)((long long)(o) >> 32), (long)(o)
#elif defined __i386__ || (defined __riscv && __riscv_xlen == 32)      /* (the next two) */
#define OFF(o) (long)(o), (long)((long long)(o) >> 32)
#else
#define OFF(o) (o)
#endif

int main(void)
{
    const char *dir = getenv("LFSDIR") ? getenv("LFSDIR") : "/tmp";   /* (a RAM file system: its largest file INT64_MAX) */
    char path[256];
    snprintf(path, sizeof path, "%s/lfsoffXXXXXX", dir);
    int fd = mkstemp(path);
    if (fd < 0) {
        printf("lfsofftest: FAIL mkstemp: %s\n", strerror(errno));
        return 1;
    }
    unlink(path);
    static char buf[8192];
    memset(buf, 'x', sizeof buf);
    CHECK(write(fd, "hello", 5) == 5, "write");

    /* the raw system calls: libc may check the offset itself */
    long r = syscall(SYS_pwrite64, fd, buf, 8192L, OFF(-4096L));
    CHECK(r < 0 && errno == EINVAL, "pwrite at -4096: %ld %s", r, strerror(errno));
    r = syscall(SYS_pwrite64, fd, buf, 4096L, OFF(-4096L * 1000));
    CHECK(r < 0 && errno == EINVAL, "pwrite at a large negative offset: %ld %s", r, strerror(errno));
    r = syscall(SYS_pread64, fd, buf, 8192L, OFF(-4096L));
    CHECK(r < 0 && errno == EINVAL, "pread at -4096: %ld %s", r, strerror(errno));

    CHECK(lseek(fd, INT64_MAX, SEEK_SET) == INT64_MAX, "lseek to INT64_MAX");
    errno = 0;
    CHECK(lseek(fd, 10, SEEK_CUR) < 0 && errno == EINVAL, "lseek past INT64_MAX: %s", strerror(errno));
    errno = 0;
    r = write(fd, buf, 4096);
    CHECK(r < 0 && errno == EINVAL, "a write at INT64_MAX: %ld %s", r, strerror(errno));

    int fd2 = open(dir, O_TMPFILE | O_RDWR, 0600);
    if (fd2 >= 0) {
        loff_t in = 0, out = INT64_MAX - 2;     /* (trimmed to the 2 bytes that fit; a RAM file system may have no room) */
        errno = 0;
        r = syscall(SYS_copy_file_range, fd, &in, fd2, &out, 5L, 0);
        CHECK(r == 2 || (r < 0 && (errno == EFBIG || errno == ENOMEM)), "copy_file_range to INT64_MAX - 2 (2 bytes, or no room): %ld %s", r, strerror(errno));
        out = -4096;
        errno = 0;
        r = syscall(SYS_copy_file_range, fd, &in, fd2, &out, 5L, 0);
        CHECK(r < 0 && errno == EINVAL, "copy_file_range to -4096: %ld %s", r, strerror(errno));
        off_t so = -4096;
        errno = 0;
        r = sendfile(fd2, fd, &so, 5);
        CHECK(r < 0 && errno == EINVAL, "sendfile from -4096: %ld %s", r, strerror(errno));
        close(fd2);
    }

#if __SIZEOF_LONG__ == 8                              /* (mmap2 counts pages: no range of its can wrap) */
    errno = 0;
#ifdef __s390x__                        /* (its arguments: in memory) */
    long margs[6] = { 0, 8192, PROT_READ, MAP_SHARED, fd, -4096 };
    void *m = (void *)syscall(SYS_mmap, margs);
#else
    void *m = (void *)syscall(SYS_mmap, 0L, 8192L, (long)PROT_READ, (long)MAP_SHARED, (long)fd, -4096L);
#endif
    CHECK(m == MAP_FAILED && errno == EOVERFLOW, "mmap of a range that wraps: %p %s", m, strerror(errno));
#endif

    struct stat st;
    CHECK(fstat(fd, &st) == 0 && st.st_size == 5, "size still 5: %lld", (long long)st.st_size);
    char back[6] = { 0 };
    CHECK(pread(fd, back, 5, 0) == 5 && !strcmp(back, "hello"), "contents still there");
    close(fd);
    if (!fails)
        printf("lfsofftest: ok\n");
    return fails != 0;
}

/* rwftest (ticket 0209): pwritev2's RWF_NOAPPEND and RWF_APPEND, as Linux
   6.9 and later. musl's pwrite asks for RWF_NOAPPEND first.
   - RWF_NOAPPEND on an O_APPEND file: at the offset given;
   - RWF_APPEND on a plain one: at the end, the offset not used;
   - both at once: EINVAL; an unknown flag: EOPNOTSUPP.
   Runs on Linux the same. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

#ifndef RWF_APPEND
#define RWF_APPEND 0x10
#endif
#ifndef RWF_NOAPPEND
#define RWF_NOAPPEND 0x20
#endif

static int bad;
#define CHECK(c, what) do { if (!(c)) { printf("rwftest: FAIL %s (errno %d)\n", what, errno); bad++; } } while (0)

int main(void)
{
    const char *path = "/tmp/rwftest.file";
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && write(fd, "abcdef", 6) == 6, "a file");
    close(fd);
    char buf[16];

    fd = open(path, O_RDWR | O_APPEND);
    struct iovec v = { "XY", 2 };
    CHECK(pwritev2(fd, &v, 1, 1, RWF_NOAPPEND) == 2, "RWF_NOAPPEND write");
    memset(buf, 0, sizeof buf);
    CHECK(pread(fd, buf, sizeof buf - 1, 0) == 6 && strcmp(buf, "aXYdef") == 0, "... at the offset, not the end");
    errno = 0;
    CHECK(pwritev2(fd, &v, 1, 0, RWF_APPEND | RWF_NOAPPEND) == -1 && errno == EINVAL, "both: EINVAL");
    errno = 0;
    CHECK(pwritev2(fd, &v, 1, 0, 0x40000000) == -1 && errno == EOPNOTSUPP, "an unknown flag: EOPNOTSUPP");
    close(fd);

    fd = open(path, O_RDWR);
    struct iovec z = { "Z", 1 };
    CHECK(pwritev2(fd, &z, 1, 0, RWF_APPEND) == 1, "RWF_APPEND write");
    memset(buf, 0, sizeof buf);
    CHECK(pread(fd, buf, sizeof buf - 1, 0) == 7 && strcmp(buf, "aXYdefZ") == 0, "... at the end");
    CHECK(pwritev2(fd, &z, 1, 0, 0) == 1 && pread(fd, buf, 1, 0) == 1 && buf[0] == 'Z', "a plain one after it: at the offset");
    close(fd);
    unlink(path);
    printf(bad ? "rwftest: FAILED\n" : "rwftest: ok\n");
    return bad != 0;
}

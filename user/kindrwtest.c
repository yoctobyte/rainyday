/* Rainyday: read and write on files that have neither (ticket 0055: the
   fuzzer's first panic, a 0-byte write to such a file reached a NULL
   inode). A pidfd and the vfio container: EINVAL, as on Linux, for 0 and
   1 bytes, with O_APPEND too; an mqueue's read still its status line. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int fd)
{
    char b[8] = "x";
    for (int n = 0; n <= 1; n++) {
        errno = 0;
        long r = read(fd, b, (size_t)n);
        if (r != -1 || errno != EINVAL)
            printf("kindrwtest: FAIL %s: read %d: %ld (%s)\n", what, n, r, strerror(errno)), bad++;
        errno = 0;
        r = write(fd, b, (size_t)n);
        if (r != -1 || errno != EINVAL)
            printf("kindrwtest: FAIL %s: write %d: %ld (%s)\n", what, n, r, strerror(errno)), bad++;
    }
    fcntl(fd, F_SETFL, O_APPEND);
    errno = 0;
    long r = write(fd, b, 0);
    if (r != -1 || errno != EINVAL)
        printf("kindrwtest: FAIL %s: O_APPEND write 0: %ld (%s)\n", what, r, strerror(errno)), bad++;
}

int main(void)
{
    int fd = (int)syscall(SYS_pidfd_open, getpid(), 0);
    if (fd < 0)
        printf("kindrwtest: FAIL pidfd_open: %s\n", strerror(errno)), bad++;
    else
        check("pidfd", fd);
    int c = open("/dev/vfio/vfio", O_RDWR);
    if (c >= 0)                         /* (only where the gate is built in) */
        check("vfio container", c);
    struct mq_attr at = { .mq_maxmsg = 4, .mq_msgsize = 16 };
    mqd_t q = mq_open("/kindrw", O_RDWR | O_CREAT, 0600, &at);
    if (q < 0) {
        printf("kindrwtest: FAIL mq_open: %s\n", strerror(errno)), bad++;
    } else {
        char s[128] = "";
        long r = read(q, s, sizeof s - 1);
        if (r <= 0 || strncmp(s, "QSIZE:", 6) != 0)
            printf("kindrwtest: FAIL mqueue read: %ld \"%.20s\"\n", r, s), bad++;
        mq_unlink("/kindrw");
    }
    if (!bad)
        printf("kindrwtest: ok\n");
    return bad != 0;
}

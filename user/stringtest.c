/* Rainyday: user strings are read once (ticket 0020).
   A thread toggles a string's terminator while system calls take it:
   memfd_create's name (the kernel measured it, then copied it into a
   260-byte stack buffer: the audit's C8), an extended attribute's name
   (a 256-byte one), and execve's argv (measured, then copied into a heap
   buffer of the measured size). Each call must fail cleanly or succeed
   with a name no longer than the limit; the kernel must live.
   Prints "stringtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#define LEN 4000

static char buf[LEN];
static volatile int stop;

static void *toggler(void *arg)
{
    (void)arg;
    while (!stop) {                     /* the terminator at 10 comes and goes */
        buf[10] = 0;
        __asm__ volatile("" ::: "memory");
        buf[10] = 'A';
        __asm__ volatile("" ::: "memory");
    }
    return 0;
}

static int fail(const char *what, int err)
{
    stop = 1;
    printf("stringtest: FAIL %s (errno %d)\n", what, err);
    return 1;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(void)
{
    memset(buf, 'A', sizeof buf);
    buf[LEN - 1] = 0;                   /* (always a terminator, far out) */
    pthread_t t;
    if (pthread_create(&t, 0, toggler, 0))
        return fail("pthread_create", errno);

    char file[] = "/tmp/stringtest.XXXXXX";
    int xf = mkstemp(file);
    if (xf < 0)
        return fail("mkstemp", errno);
    char *argv[] = { buf, 0 };
    long n_memfd = 0, n_xattr = 0, n_exec = 0;
    double end = now() + 3;
    while (now() < end) {
        int fd = memfd_create(buf, 0);
        if (fd >= 0) {
            char link[64], target[600];
            snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
            ssize_t n = readlink(link, target, sizeof target);
            close(fd);
            if (n > 6 + 249 + 10)       /* "memfd:" + the name + " (deleted)" */
                return fail("a memfd name longer than 249", 0);
            n_memfd++;
        } else if (errno != EINVAL) {
            return fail("memfd_create", errno);
        }
        if (fsetxattr(xf, buf, "v", 1, 0) == 0 || errno == ERANGE || errno == ENOTSUP ||
            errno == EOPNOTSUPP || errno == EINVAL)
            n_xattr++;
        else
            return fail("fsetxattr", errno);
        if (execve("/nonexistent/stringtest", argv, 0) < 0 &&
            (errno == ENOENT || errno == EFAULT || errno == E2BIG))
            n_exec++;
        else
            return fail("execve", errno);
    }
    stop = 1;
    pthread_join(t, 0);
    unlink(file);
    printf("stringtest: %ld memfd, %ld xattr, %ld execve calls under a racing terminator\n",
           n_memfd, n_xattr, n_exec);
    printf("stringtest: ok\n");
    return 0;
}

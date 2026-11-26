/* Rainyday: epolls in epolls (ticket 0032): a chain stops at Linux's depth
   (ELOOP), a loop is refused, and a fan-out of dup'd entries across the
   allowed levels is checked quickly (each nested epoll once: it was 2^n
   under the kernel lock, and a long chain overflowed the kernel stack).
   Prints "epollnesttest: ok". */
#include <errno.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("epollnesttest: FAIL %s (errno %d)\n", what, errno);
        bad++;
    }
}

static int add(int ep, int fd)
{
    struct epoll_event e = { EPOLLIN, { .fd = fd } };
    return epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int e[16], made = 0;
    for (int i = 0; i < 16; i++)
        e[i] = epoll_create1(0);
    for (int i = 0; i < 15; i++) {      /* e[i] watches e[i+1] */
        if (add(e[i], e[i + 1]) < 0)
            break;
        made++;
    }
    int err = errno;
    printf("epollnesttest: chain of %d additions, then errno %d\n", made, err);
    check("a chain stops at 4 nested (ELOOP)", made == 4 && err == ELOOP);
    /* adding on top of a full chain is refused too */
    int top = epoll_create1(0);
    errno = 0;
    check("one above the chain: ELOOP", add(top, e[0]) < 0 && errno == ELOOP);
    /* a loop: the last of a short chain watching the first */
    int a = epoll_create1(0), b = epoll_create1(0);
    add(a, b);
    errno = 0;
    check("a loop: ELOOP", add(b, a) < 0 && errno == ELOOP);
    /* fan-out: 4 levels, each watching the next through 200 dup'd descriptors */
    int f[5];
    for (int i = 0; i < 5; i++)
        f[i] = epoll_create1(0);
    int ok = 1;
    for (int i = 0; i < 4 && ok; i++)
        for (int k = 0; k < 200 && ok; k++) {
            int d = dup(f[i + 1]);
            ok = d >= 0 && add(f[i], d) == 0;
        }
    check("fan-out built", ok);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    struct epoll_event out[8];
    int n = epoll_wait(f[0], out, 8, 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double s = (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("epollnesttest: fan-out wait %d in %.3f s\n", n, s);
    check("fan-out: nothing ready, quickly", n == 0 && s < 1.0);
    if (!bad)
        printf("epollnesttest: ok\n");
    return bad != 0;
}

/* Rainyday: select reads and writes whole fd sets (ticket 0048).
   The kernel read only the first 64 bits of each set but looped up to
   nfds: fd 64+k looked asked for whenever fd k was, and select(256, ...)
   with a low fd set failed EBADF (TinyX's Xfbdev spun on it). Here: low
   fds with nfds 256 and FD_SETSIZE; descriptors at 70 and 130, ready and
   reported in their own words; a closed descriptor below nfds is EBADF;
   bits at nfds and above are not looked at; the exception set comes
   back empty. Prints "selecttest: ok". */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

static int bad;

static void fail(const char *what)
{
    printf("selecttest: FAIL %s (errno %d)\n", what, errno);
    bad = 1;
}

/* the fds set in s below n, as a string */
static const char *list(const fd_set *s, int n)
{
    static char b[256];
    b[0] = 0;
    for (int fd = 0; fd < n; fd++)
        if (FD_ISSET(fd, s))
            snprintf(b + strlen(b), sizeof b - strlen(b), "%s%d", b[0] ? "," : "", fd);
    return b;
}

int main(void)
{
    int p[2], q[2];
    if (pipe(p) || pipe(q))
        fail("pipe");
    if (write(p[1], "x", 1) != 1)
        fail("write");
    /* q's ends at 70 and 130: past the first word, and the second */
    if (dup2(q[0], 70) != 70 || dup2(q[1], 130) != 130)
        fail("dup2");
    close(q[0]);
    close(q[1]);
    if (write(130, "y", 1) != 1)
        fail("write 130");

    struct timeval zero = { 0, 0 };
    fd_set r, w, e;
    int ns[] = { 256, FD_SETSIZE };
    for (int i = 0; i < 2; i++) {
        FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&e);
        FD_SET(p[0], &r);               /* (ready: a byte waits) */
        FD_SET(p[1], &w);               /* (ready: room in the pipe) */
        FD_SET(70, &r);                 /* (ready) */
        FD_SET(130, &w);                /* (ready) */
        FD_SET(p[0], &e);
        struct timeval t = zero;
        int n = select(ns[i], &r, &w, &e, &t);
        char want_r[32], want_w[32];
        snprintf(want_r, sizeof want_r, "%d,70", p[0]);
        snprintf(want_w, sizeof want_w, "%d,130", p[1]);
        if (n != 4) {
            printf("selecttest: nfds %d: %d ready, read {%s}", ns[i], n, list(&r, FD_SETSIZE));
            printf(" write {%s}\n", list(&w, FD_SETSIZE));
            fail("select with low and high descriptors");
        } else if (strcmp(list(&r, FD_SETSIZE), want_r) || strcmp(list(&w, FD_SETSIZE), want_w) ||
                   strcmp(list(&e, FD_SETSIZE), "")) {
            fail("the sets written back");
        }
    }

    /* a descriptor below nfds that is not open: EBADF */
    FD_ZERO(&r);
    FD_SET(p[0], &r);
    FD_SET(200, &r);
    struct timeval t = zero;
    if (select(256, &r, 0, 0, &t) != -1 || errno != EBADF)
        fail("a closed descriptor below nfds not EBADF");

    /* bits at nfds and above: not looked at */
    FD_ZERO(&r);
    FD_SET(p[0], &r);
    FD_SET(200, &r);
    t = zero;
    int n = select(100, &r, 0, 0, &t);
    if (n != 1 || !FD_ISSET(p[0], &r))
        fail("a bit past nfds looked at");

    /* only a high descriptor, with a timeout: it becomes ready */
    char c;
    if (read(70, &c, 1) != 1)
        fail("read 70");
    FD_ZERO(&r);
    FD_SET(70, &r);
    struct timeval wait = { 0, 200000 };
    n = select(71, &r, 0, 0, &wait);
    if (n != 0 || FD_ISSET(70, &r))
        fail("an empty pipe at 70 reported ready");
    if (bad)
        return 1;
    printf("selecttest: ok\n");
    return 0;
}

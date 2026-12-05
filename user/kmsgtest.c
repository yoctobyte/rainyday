/* Rainyday: /dev/kmsg. Read: one record a read, "prio,seq,usec,flags;text\n",
   the numbers one after another; a buffer too small EINVAL; after
   SEEK_END nothing (O_NONBLOCK: EAGAIN). Written "<5>text": a record of
   priority 13 (LOG_USER, a facility of 0), read back after SEEK_END, poll
   says POLLIN. "kmsgtest ro" leaves the write out (on a host's log).
   Prints "kmsgtest: ok". */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("kmsgtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int parse(const char *r, unsigned *prio, unsigned long long *seq, const char **text)
{
    unsigned long long us;
    char fl;
    int k = 0;
    if (sscanf(r, "%u,%llu,%llu,%c;%n", prio, seq, &us, &fl, &k) != 4 || !k || (fl != '-' && fl != 'c'))
        return -1;
    *text = r + k;
    return r[strlen(r) - 1] == '\n' ? 0 : -1;
}

int main(int argc, char **argv)
{
    int ro = argc > 1 && strcmp(argv[1], "ro") == 0;
    static char a[8192], b[8192];
    unsigned pa, pb;
    unsigned long long sa, sb;
    const char *ta, *tb;
    int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    check("open", fd >= 0);
    long na = read(fd, a, sizeof a - 1), nb = read(fd, b, sizeof b - 1);
    check("two records", na > 0 && nb > 0);
    a[na > 0 ? na : 0] = b[nb > 0 ? nb : 0] = 0;
    check("the form", parse(a, &pa, &sa, &ta) == 0 && parse(b, &pb, &sb, &tb) == 0);
    check("numbered one after another", sb == sa + 1);
    char small[4];
    errno = 0;
    check("too small: EINVAL", read(fd, small, sizeof small) == -1 && errno == EINVAL);
    check("SEEK_END", lseek(fd, 0, SEEK_END) == 0);
    errno = 0;
    long nz = read(fd, a, sizeof a);
    check("after the end: EAGAIN", (nz == -1 && errno == EAGAIN) || nz > 0);  /* (or one just logged) */
    if (!ro) {
        lseek(fd, 0, SEEK_END);
        int w = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        const char *m = "<5>kmsgtest: hello\n";
        check("write", w >= 0 && write(w, m, strlen(m)) == (long)strlen(m));
        close(w);
        struct pollfd p = { fd, POLLIN, 0 };
        check("poll: POLLIN", poll(&p, 1, 2000) == 1 && (p.revents & POLLIN));
        int found = 0;
        for (int i = 0; i < 50 && !found; i++) {
            long n = read(fd, a, sizeof a - 1);
            if (n <= 0)
                break;
            a[n] = 0;
            if (parse(a, &pa, &sa, &ta) == 0 && strncmp(ta, "kmsgtest: hello\n", 16) == 0)
                found = pa == 13 ? 1 : -1;
        }
        check("read back, priority 13", found == 1);
    }
    close(fd);
    if (!bad)
        printf("kmsgtest: ok\n");
    return bad;
}

/* Rainyday: splice, tee and vmsplice. File to pipe and back with offsets,
   pipe to pipe, tee keeping the source, vmsplice in and out, nonblocking,
   and the errors. Prints "splicetest: ok".   splicetest [DIR] */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/sendfile.h>
#include <sys/uio.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("splicetest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char path[256], path2[256];
    snprintf(path, sizeof path, "%s/splice.%d", dir, getpid());
    snprintf(path2, sizeof path2, "%s/splice2.%d", dir, getpid());
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    check("open", fd >= 0);
    check("fill", write(fd, "0123456789abcdefghij", 20) == 20);

    int p[2], q[2];
    check("pipes", pipe(p) == 0 && pipe(q) == 0);

    /* file -> pipe, at an offset: the file's own offset stays */
    loff_t off = 5;
    check("file to pipe", splice(fd, &off, p[1], 0, 6, 0) == 6 && off == 11);
    check("offset kept", lseek(fd, 0, SEEK_CUR) == 20);
    /* tee: q gets a copy, p keeps it */
    check("tee", tee(p[0], q[0 + 1], 100, 0) == 6);
    char b[64] = "";
    check("tee copy", read(q[0], b, sizeof b) == 6 && memcmp(b, "56789a", 6) == 0);
    /* pipe -> file at an offset */
    int out = open(path2, O_RDWR | O_CREAT | O_TRUNC, 0600);
    loff_t o2 = 3;
    check("pipe to file", splice(p[0], 0, out, &o2, 4, 0) == 4 && o2 == 7);
    memset(b, 0, sizeof b);
    check("written", pread(out, b, 16, 0) == 7 && memcmp(b + 3, "5678", 4) == 0);
    /* the rest, pipe -> pipe */
    check("pipe to pipe", splice(p[0], 0, q[1], 0, 100, 0) == 2);
    check("moved", read(q[0], b, sizeof b) == 2 && memcmp(b, "9a", 2) == 0);
    /* file -> pipe with the file's offset */
    lseek(fd, 10, SEEK_SET);
    check("own offset", splice(fd, 0, p[1], 0, 3, 0) == 3 && lseek(fd, 0, SEEK_CUR) == 13);
    check("own offset data", read(p[0], b, 3) == 3 && memcmp(b, "abc", 3) == 0);
    /* end of file: 0 */
    off = 20;
    check("eof", splice(fd, &off, p[1], 0, 10, 0) == 0);

    /* nonblocking on an empty pipe */
    check("nonblock", splice(p[0], 0, q[1], 0, 10, SPLICE_F_NONBLOCK) == -1 && errno == EAGAIN);
    check("tee nonblock", tee(p[0], q[1], 10, SPLICE_F_NONBLOCK) == -1 && errno == EAGAIN);

    /* vmsplice in, and out */
    char x1[] = "hello ", x2[] = "world";
    struct iovec v[2] = { { x1, 6 }, { x2, 5 } };
    check("vmsplice in", vmsplice(p[1], v, 2, 0) == 11);
    char r1[6], r2[5];
    struct iovec w[2] = { { r1, 6 }, { r2, 5 } };
    check("vmsplice out", vmsplice(p[0], w, 2, 0) == 11 && memcmp(r1, "hello ", 6) == 0 &&
                          memcmp(r2, "world", 5) == 0);

    /* the errors */
    check("no pipe", splice(fd, 0, out, 0, 1, 0) == -1 && errno == EINVAL);
    off = 0;
    check("offset on a pipe", splice(p[0], &off, out, 0, 1, 0) == -1 && errno == ESPIPE);
    check("same pipe", splice(p[0], 0, p[1], 0, 1, 0) == -1 && errno == EINVAL);
    check("tee same", tee(p[0], p[1], 1, 0) == -1 && errno == EINVAL);
    check("tee file", tee(fd, p[1], 1, 0) == -1 && errno == EINVAL);
    check("vmsplice file", vmsplice(fd, v, 1, 0) == -1 && errno == EBADF);
    check("wrong end", splice(fd, 0, p[0], 0, 1, 0) == -1 && errno == EBADF);

    /* the writer gone: 0 from an empty pipe */
    close(p[1]);
    check("no writers", splice(p[0], 0, out, 0, 10, 0) == 0);
    close(q[0]);
    signal(SIGPIPE, SIG_IGN);
    off = 0;
    check("no readers", splice(fd, &off, q[1], 0, 10, 0) == -1 && errno == EPIPE);

    /* an end not open that way: EBADF at once (systemd's copy_bytes with
       a read end for both, which waited on its own empty pipe); a pipe
       to copy_file_range: EINVAL */
    int rp[2];
    check("pipe", pipe(rp) == 0);
    errno = 0;
    check("sendfile into a read end: EBADF", sendfile(rp[0], rp[0], 0, 1) == -1 && errno == EBADF);
    errno = 0;
    check("sendfile from a write end: EBADF", sendfile(rp[1], rp[1], 0, 1) == -1 && errno == EBADF);
    errno = 0;
    check("copy_file_range of pipes: EINVAL", copy_file_range(rp[0], 0, rp[1], 0, 1, 0) == -1 && errno == EINVAL);
    close(rp[0]);
    close(rp[1]);

    /* sendfile into a socket that takes part of a chunk (its buffer full,
       a slow reader): every byte arrives, in order (the file's offset
       went past what was not sent: bytes lost, an early 0) */
    {
        enum { SN = 70677 };
        static unsigned char want[SN], got[SN + 1000];
        for (int i = 0; i < SN; i++)
            want[i] = (unsigned char)(i * 7 + i / 4096);
        int f = open(path, O_RDWR | O_TRUNC);
        int sp[2];
        int ok = f >= 0 && write(f, want, SN) == SN && lseek(f, 0, SEEK_SET) == 0 &&
                 socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0;
        pid_t c = ok ? fork() : -1;
        if (c == 0) {
            close(sp[0]);
            long left = SN;
            while (left > 0) {
                long r = sendfile(sp[1], f, 0, (size_t)left);
                if (r <= 0)
                    _exit(1);
                left -= r;
            }
            _exit(0);
        }
        long n = 0, r;
        if (ok) {
            close(sp[1]);
            while (n <= SN && (r = read(sp[0], got + n, 1000)) > 0) {
                n += r;
                usleep(1000);
            }
            close(sp[0]);
        }
        int st = 0;
        if (c > 0)
            waitpid(c, &st, 0);
        if (f >= 0)
            close(f);
        check("sendfile into a slow socket: every byte, in order",
              c > 0 && n == SN && !memcmp(got, want, SN) && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }

    /* what cannot be spliced says so at once, its pipe empty or not; only
       an end that could waits (LTP's splice03, 07). An alarm ends the wait
       of a kernel that waits all the same */
    {
        int e[2], ep = epoll_create1(0), d = open(dir, O_RDONLY | O_DIRECTORY);
        int ap = open(path, O_RDWR | O_CREAT | O_APPEND, 0600);
        int ev = eventfd(0, 0);
        check("pipe", pipe(e) == 0);
        alarm(60);
        errno = 0;
        check("empty pipe to an epoll: EINVAL", splice(e[0], 0, ep, 0, 1, 0) == -1 && errno == EINVAL);
        errno = 0;
        check("epoll to a pipe: EINVAL", splice(ep, 0, e[1], 0, 1, 0) == -1 && errno == EINVAL);
        errno = 0;
        check("eventfd to a pipe: EINVAL", splice(ev, 0, e[1], 0, 8, 0) == -1 && errno == EINVAL);
        errno = 0;
        check("directory to a pipe: EINVAL", splice(d, 0, e[1], 0, 1, 0) == -1 && errno == EINVAL);
        errno = 0;
        check("pipe to an O_APPEND file: EINVAL", splice(e[0], 0, ap, 0, 1, 0) == -1 && errno == EINVAL);

        /* vmsplice: as much as there is room for, EAGAIN when full and
           asked not to wait, waiting when not (LTP's vmsplice01, 04) */
        int cap = fcntl(e[1], F_GETPIPE_SZ);
        long pg = sysconf(_SC_PAGESIZE);
        char *big = aligned_alloc((size_t)pg, (size_t)cap * 2), *back = malloc((size_t)cap * 2);
        for (int i = 0; i < cap * 2; i++)
            big[i] = (char)(i * 7 + i / 4096);
        struct iovec two[2] = { { big, (size_t)pg }, { big + pg, (size_t)(cap * 2 - pg) } };   /* (whole pages: Linux's pipe holds so many) */
        errno = 0;
        check("vmsplice out of an empty pipe, not waiting: EAGAIN",
              vmsplice(e[0], two, 2, SPLICE_F_NONBLOCK) == -1 && errno == EAGAIN);
        check("vmsplice of two pipes' worth: one", vmsplice(e[1], two, 2, 0) == cap);
        errno = 0;
        check("vmsplice into a full pipe, not waiting: EAGAIN",
              vmsplice(e[1], two, 2, SPLICE_F_NONBLOCK) == -1 && errno == EAGAIN);
        pid_t c = fork();
        if (c == 0) {
            struct iovec one = { big + cap, 5 };
            _exit(vmsplice(e[1], &one, 1, 0) == 5 ? 0 : 1);
        }
        usleep(200000);
        int st = -1;
        check("vmsplice into a full pipe waits", waitpid(c, &st, WNOHANG) == 0);
        long n = 0, r;
        while (n < cap + 5 && (r = read(e[0], back + n, (size_t)(cap + 5 - n))) > 0)
            n += r;
        check("... until there is room", waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0);
        check("every byte of both, in order", n == cap + 5 && !memcmp(back, big, (size_t)n));
        alarm(0);
        free(big);
        free(back);
        close(e[0]);
        close(e[1]);
        close(ep);
        close(ev);
        close(d);
        close(ap);
    }

    unlink(path);
    unlink(path2);
    if (!bad)
        printf("splicetest: ok\n");
    return bad;
}

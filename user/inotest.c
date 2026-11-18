/* Rainyday: inotify. Watches on a directory and on a file: create, open,
   modify, access, close, attrib, moves (with one cookie), delete, the
   watched file's own deletion, oneshot, the mask flags, rm_watch, merged
   events, FIONREAD, nonblocking reads, a buffer too small, poll.
   Prints "inotest: ok".   inotest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("inotest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

/* the events read, as "wd:MASK:name" words */
static char got[4096];
static uint32_t cookies[64];
static int ncookies;

static void drain(int fd)
{
    char buf[4096] __attribute__((aligned(8)));
    got[0] = 0;
    ncookies = 0;
    for (;;) {
        long n = read(fd, buf, sizeof buf);
        if (n <= 0)
            break;
        for (long i = 0; i < n;) {
            struct inotify_event *e = (struct inotify_event *)(buf + i);
            char one[300];
            snprintf(one, sizeof one, "%d:%x:%s ", e->wd, e->mask, e->len ? e->name : "");
            strncat(got, one, sizeof got - strlen(got) - 1);
            if (e->cookie && ncookies < 64)
                cookies[ncookies++] = e->cookie;
            i += sizeof *e + e->len;
        }
    }
}

static int has(const char *s)
{
    if (!strstr(got, s)) {
        printf("inotest: wanted %s in: %s\n", s, got);
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    const char *base = argc > 1 ? argv[1] : "/tmp";
    char dir[256], f1[300], f2[300], sub[300];
    snprintf(dir, sizeof dir, "%s/inotest.%d", base, getpid());
    snprintf(f1, sizeof f1, "%s/a", dir);
    snprintf(f2, sizeof f2, "%s/b", dir);
    snprintf(sub, sizeof sub, "%s/sub", dir);
    check("mkdir", mkdir(dir, 0755) == 0);

    int in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    check("init", in >= 0);
    int wd = inotify_add_watch(in, dir, IN_ALL_EVENTS);
    check("add dir", wd > 0);
    check("same watch", inotify_add_watch(in, dir, IN_ALL_EVENTS) == wd);
    check("mask_create", inotify_add_watch(in, dir, IN_CREATE | IN_MASK_CREATE) == -1 && errno == EEXIST);
    check("no events", inotify_add_watch(in, dir, 0) == -1 && errno == EINVAL);
    check("missing", inotify_add_watch(in, "/no/such", IN_ALL_EVENTS) == -1 && errno == ENOENT);
    check("not inotify", inotify_add_watch(0, dir, IN_ALL_EVENTS) == -1 && errno == EINVAL);
    char b1;
    check("empty: EAGAIN", read(in, &b1, 1) == -1 && errno == EAGAIN);

    /* a file made, written twice (one MODIFY: merged), closed */
    int fd = open(f1, O_WRONLY | O_CREAT, 0644);
    check("create", fd >= 0);
    check("write", write(fd, "hello", 5) == 5 && write(fd, "world", 5) == 5);
    close(fd);
    int avail = 0;
    check("FIONREAD", ioctl(in, FIONREAD, &avail) == 0 && avail >= 4 * 32);
    struct inotify_event small;
    check("too small", read(in, &small, sizeof small) == -1 && errno == EINVAL);
    drain(in);
    char want[300];
    snprintf(want, sizeof want, "%d:100:a %d:20:a %d:2:a %d:8:a ", wd, wd, wd, wd);
    check("create open modify close_write", has(want));

    /* read: open, access, close_nowrite; and a watch on the file itself */
    int fw = inotify_add_watch(in, f1, IN_ACCESS | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF);
    check("add file", fw > 0 && fw != wd);
    check("onlydir", inotify_add_watch(in, f1, IN_ACCESS | IN_ONLYDIR) == -1 && errno == ENOTDIR);
    fd = open(f1, O_RDONLY);
    char buf[16];
    check("read", read(fd, buf, sizeof buf) == 10);
    close(fd);
    drain(in);
    snprintf(want, sizeof want, "%d:20:a %d:1:a %d:1: %d:10:a ", wd, wd, fw, wd);
    check("open access close_nowrite", has(want));

    /* attrib */
    chmod(f1, 0600);
    drain(in);
    snprintf(want, sizeof want, "%d:4:a %d:4: ", wd, fw);
    check("attrib", has(want));

    /* a move: from and to with one cookie, and the file's own */
    check("rename", rename(f1, f2) == 0);
    drain(in);
    snprintf(want, sizeof want, "%d:40:a %d:80:b %d:800: ", wd, wd, fw);
    check("moves", has(want));
    check("one cookie", ncookies == 2 && cookies[0] == cookies[1] && cookies[0] != 0);

    /* the watched file goes: DELETE in the directory, DELETE_SELF, IGNORED */
    check("unlink", unlink(f2) == 0);
    drain(in);
    snprintf(want, sizeof want, "%d:4: %d:400: %d:8000: %d:200:b ", fw, fw, fw, wd);
    check("delete", has(want));

    /* a directory: ISDIR */
    check("mkdir sub", mkdir(sub, 0755) == 0);
    check("rmdir sub", rmdir(sub) == 0);
    drain(in);
    snprintf(want, sizeof want, "%d:40000100:sub %d:40000200:sub ", wd, wd);
    check("isdir", has(want));

    /* mask_add, oneshot, rm_watch */
    check("narrow", inotify_add_watch(in, dir, IN_CREATE) == wd);
    check("mask_add", inotify_add_watch(in, dir, IN_DELETE | IN_MASK_ADD) == wd);
    fd = open(f1, O_WRONLY | O_CREAT, 0644);
    check("write x", write(fd, "x", 1) == 1);
    close(fd);
    unlink(f1);
    drain(in);
    snprintf(want, sizeof want, "%d:100:a %d:200:a ", wd, wd);
    check("narrowed", has(want) && !strstr(got, ":2:a"));
    check("rm_watch", inotify_rm_watch(in, wd) == 0);
    check("rm again", inotify_rm_watch(in, wd) == -1 && errno == EINVAL);
    drain(in);
    snprintf(want, sizeof want, "%d:8000: ", wd);
    check("ignored", has(want));

    int one = inotify_add_watch(in, dir, IN_CREATE | IN_ONESHOT);
    check("oneshot", one > 0);
    close(open(f1, O_WRONLY | O_CREAT, 0644));
    close(open(f2, O_WRONLY | O_CREAT, 0644));
    drain(in);
    snprintf(want, sizeof want, "%d:100:a %d:8000: ", one, one);
    check("oneshot once", has(want) && !strstr(got, ":100:b"));

    /* poll: ready when there is something */
    int w2 = inotify_add_watch(in, dir, IN_DELETE);
    struct pollfd p = { in, POLLIN, 0 };
    check("poll empty", poll(&p, 1, 0) == 0);
    unlink(f1);
    check("poll ready", poll(&p, 1, 1000) == 1 && (p.revents & POLLIN));
    drain(in);
    snprintf(want, sizeof want, "%d:200:a ", w2);
    check("poll event", has(want));

    /* blocking read wakes on an event from a child */
    int bl = inotify_init();
    int bw = inotify_add_watch(bl, dir, IN_CREATE);
    if (fork() == 0) {
        usleep(50000);
        close(open(f1, O_WRONLY | O_CREAT, 0644));
        _exit(0);
    }
    char eb[512] __attribute__((aligned(8)));
    long n = read(bl, eb, sizeof eb);
    check("blocking read", n >= (long)sizeof(struct inotify_event) &&
                           ((struct inotify_event *)eb)->wd == bw &&
                           strcmp(((struct inotify_event *)eb)->name, "a") == 0);
    close(bl);

    unlink(f1);
    unlink(f2);
    rmdir(dir);
    close(in);
    if (!bad)
        printf("inotest: ok\n");
    return bad;
}

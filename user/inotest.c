/* Rainyday: inotify. Watches on a directory and on a file: create, open,
   modify, access, close, attrib, moves (with one cookie), delete, the
   watched file's own deletion, oneshot, the mask flags, rm_watch, merged
   events, FIONREAD, nonblocking reads, a buffer too small, poll, fdinfo;
   as root the limits a user has (proc/sys/fs/inotify).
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
#include <sys/wait.h>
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

static int sysctl(const char *name, int set, int v)
{
    char path[100], t[32];
    snprintf(path, sizeof path, "/proc/sys/fs/inotify/%s", name);
    int fd = open(path, set ? O_WRONLY : O_RDONLY), n;
    if (fd < 0)
        return -1;
    if (set) {
        n = snprintf(t, sizeof t, "%d\n", v);
        n = write(fd, t, (size_t)n) == n ? 0 : -1;
    } else {
        n = (int)read(fd, t, sizeof t - 1);
        t[n > 0 ? n : 0] = 0;
        n = n > 0 ? atoi(t) : -1;
    }
    close(fd);
    return n;
}

/* a line a watch in /proc/self/fdinfo, with the inode's number */
static void fdinfo(int in, const char *dir)
{
    char path[64], text[4096], want[64];
    struct stat st;
    int wd = inotify_add_watch(in, dir, IN_CREATE);
    snprintf(path, sizeof path, "/proc/self/fdinfo/%d", in);
    int fd = open(path, O_RDONLY);
    long n = read(fd, text, sizeof text - 1);
    text[n > 0 ? n : 0] = 0;
    close(fd);
    stat(dir, &st);
    snprintf(want, sizeof want, "inotify wd:%x ino:%lx sdev:", wd, (unsigned long)st.st_ino);
    if (!strstr(text, want)) {
        printf("inotest: wanted %s in: %s\n", want, text);
        bad = 1;
    }
}

/* /proc/sys/fs/inotify's numbers, each a user's own: one user at the limit
   does not keep another from theirs. Root's to set. */
#define MANY 600
static void limits(const char *base)
{
    int watches = sysctl("max_user_watches", 0, 0), instances = sysctl("max_user_instances", 0, 0),
        queued = sysctl("max_queued_events", 0, 0);
    check("the limits read", watches >= 8192 && instances >= 128 && queued == 16384);
    check("negative refused", sysctl("max_user_watches", 1, -1) == -1 && errno == EINVAL);
    char dir[256], f[300];
    snprintf(dir, sizeof dir, "%s/inolim.%d", base, getpid());
    check("mkdir", mkdir(dir, 0755) == 0);
    for (int i = 0; i < 2 * MANY; i++) {        /* (each user's own: no events from the other) */
        snprintf(f, sizeof f, "%s/%d", dir, i);
        close(open(f, O_WRONLY | O_CREAT, 0644));
    }
    check("set", sysctl("max_user_watches", 1, MANY) == 0 && sysctl("max_user_instances", 1, 3) == 0 &&
                 sysctl("max_queued_events", 1, 4) == 0);
    fflush(stdout);
    int go[2], full[2], st;
    pid_t users[2];
    check("pipes", pipe(go) == 0 && pipe(full) == 0);
    for (int u = 0; u < 2; u++) {       /* two users, both at their limits at once */
        pid_t p = users[u] = fork();
        if (p)
            continue;
        bad = 0;
        close(go[1]);
        check("setuid", setuid((uid_t)(4001 + u)) == 0);
        int in[3];
        for (int i = 0; i < 3; i++)
            check("an instance", (in[i] = inotify_init1(IN_NONBLOCK)) >= 0);
        check("one too many: EMFILE", inotify_init1(0) == -1 && errno == EMFILE);
        close(in[2]);
        check("room again", (in[2] = inotify_init1(IN_NONBLOCK)) >= 0);
        int wds[MANY];
        for (int i = 0; i < MANY; i++) {    /* over two instances: counted together */
            snprintf(f, sizeof f, "%s/%d", dir, u * MANY + i);
            if ((wds[i] = inotify_add_watch(in[i & 1], f, IN_ACCESS | IN_OPEN)) < 0) {
                check("a watch", 0);
                break;
            }
        }
        check("one too many: ENOSPC", inotify_add_watch(in[2], dir, IN_CREATE) == -1 && errno == ENOSPC);
        check("changing one is not one more", inotify_add_watch(in[0], dir, IN_OPEN) == -1 &&
              inotify_add_watch(in[1], f, IN_OPEN) == wds[MANY - 1]);
        /* every one is still found: after the hash grew, after others went */
        for (int i = 0; i < MANY; i += 3)
            if (inotify_rm_watch(in[i & 1], wds[i]) != 0) {
                check("rm_watch", 0);
                break;
            }
        drain(in[0]);
        drain(in[1]);
        for (int i = 0; i < MANY; i++) {
            char w[32];
            snprintf(f, sizeof f, "%s/%d", dir, u * MANY + i);
            drain(in[i & 1]);
            close(open(f, O_RDONLY));
            drain(in[i & 1]);
            snprintf(w, sizeof w, "%d:20: ", wds[i]);
            if (!strstr(got, w) != (i % 3 == 0)) {
                printf("inotest: file %d, wanted%s %s in: %s\n", i, i % 3 ? "" : " no", w, got);
                bad = 1;
                break;
            }
        }
        /* the queue's limit: four events, then the overflow, once */
        drain(in[1]);
        for (int i = 1; i < 20; i += 2) {
            snprintf(f, sizeof f, "%s/%d", dir, u * MANY + i);
            close(open(f, O_RDONLY));
        }
        drain(in[1]);
        int events = 0;
        for (char *c = got; (c = strchr(c, ' ')); c++)
            events++;
        check("overflow", has("-1:4000: ") && events == 5);
        char b = 0;
        check("full", write(full[1], &b, 1) == 1);
        check("go", read(go[0], &b, 1) == 0);
        _exit(bad);
    }
    char b[2];
    check("both full", read(full[0], b, 1) == 1 && read(full[0], b + 1, 1) == 1);
    close(go[1]);
    for (int u = 0; u < 2; u++)
        check("a user", waitpid(users[u], &st, 0) == users[u] && st == 0);
    /* all given back at exit: the same user starts at none */
    fflush(stdout);
    pid_t next = fork();
    if (next == 0) {
        bad = 0;
        check("setuid", setuid(4001) == 0);
        for (int i = 0; i < 3; i++)
            check("an instance after exit", inotify_init1(0) >= 0);
        _exit(bad);
    }
    check("given back", waitpid(next, &st, 0) == next && st == 0);
    check("reset", sysctl("max_user_watches", 1, watches) == 0 && sysctl("max_user_instances", 1, instances) == 0 &&
                   sysctl("max_queued_events", 1, queued) == 0);
    for (int i = 0; i < 2 * MANY; i++) {
        snprintf(f, sizeof f, "%s/%d", dir, i);
        unlink(f);
    }
    rmdir(dir);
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

    /* IN_EXCL_UNLINK: a child written after its unlink, still open, is not
       told to such a watch (a plain one is told) */
    int in2 = inotify_init1(IN_NONBLOCK);
    int ex = inotify_add_watch(in, dir, IN_MODIFY | IN_EXCL_UNLINK);
    int pl = inotify_add_watch(in2, dir, IN_MODIFY);
    int wf = open(f2, O_WRONLY);
    check("excl_unlink setup", ex > 0 && pl > 0 && wf >= 0 && write(wf, "y", 1) == 1);
    char m1[32];
    snprintf(m1, sizeof m1, "%d:2:b ", pl);
    drain(in2);                         /* (read now: a like event queued next is merged into it) */
    check("plain watch: told before the unlink", strstr(got, m1) != 0);
    unlink(f2);
    check("write after unlink", write(wf, "z", 1) == 1);
    close(wf);
    snprintf(m1, sizeof m1, "%d:2:b ", ex);
    drain(in);
    char *at = strstr(got, m1);
    check("excl_unlink: told before the unlink", at != 0);
    check("excl_unlink: not after it", !at || !strstr(at + 1, m1));
    snprintf(m1, sizeof m1, "%d:2:b ", pl);
    drain(in2);
    check("plain watch: told after the unlink", strstr(got, m1) != 0);
    inotify_rm_watch(in, ex);
    close(in2);
    drain(in);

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
    pid_t late = fork();
    if (late == 0) {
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
    check("its child", waitpid(late, 0, 0) == late);    /* (or limits' waits take it for one of theirs) */

    unlink(f1);
    unlink(f2);
    fdinfo(in, dir);
    rmdir(dir);
    close(in);
    if (getuid() == 0)
        limits(base);
    if (!bad)
        printf("inotest: ok\n");
    return bad;
}

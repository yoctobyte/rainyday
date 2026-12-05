/* Rainyday: a file's three times, in the directory given (or /tmp). Made:
   atime, mtime and ctime now; a write moves mtime and ctime, a chmod
   only ctime; futimens sets atime and mtime to the nanosecond (ctime:
   now), UTIME_OMIT leaves one, both omitted change nothing, a bad
   nanosecond count is EINVAL, a time before 1970 is kept; a read moves
   an atime older than the mtime (relatime); an entry made or removed
   moves its directory's mtime and ctime, a link or a rename only the
   file's ctime. Runs on Linux the same. Prints "fstimetest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("fstimetest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int after(struct timespec a, struct timespec b)     /* a later than b */
{
    return a.tv_sec > b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec > b.tv_nsec);
}

static int same(struct timespec a, struct timespec b)
{
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static void pause_a_little(void)
{
    struct timespec t = { 0, 30 * 1000 * 1000 };   /* (past a coarse clock's tick) */
    nanosleep(&t, 0);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char d[256], f[300], g[300], h[300];
    snprintf(d, sizeof d, "%s/fstime.%d", dir, getpid());
    snprintf(f, sizeof f, "%s/f", d);
    snprintf(g, sizeof g, "%s/g", d);
    snprintf(h, sizeof h, "%s/h", d);
    check("mkdir", mkdir(d, 0755) == 0);
    struct stat s0, s1, s2, ds0, ds1;
    time_t now = time(0);

    int fd = open(f, O_RDWR | O_CREAT | O_EXCL, 0644);
    check("made", fd >= 0 && fstat(fd, &s0) == 0);
    check("made now", s0.st_mtime >= now - 5 && s0.st_mtime <= now + 5);
    check("made: three alike", s0.st_atime >= now - 5 && s0.st_ctime >= now - 5 &&
                               !after(s0.st_mtim, s0.st_ctim) && !after(s0.st_ctim, s0.st_mtim));

    pause_a_little();
    check("write", write(fd, "hello", 5) == 5 && fstat(fd, &s1) == 0);
    check("a write: mtime", after(s1.st_mtim, s0.st_mtim));
    check("a write: ctime", after(s1.st_ctim, s0.st_ctim));
    check("a write: not atime", same(s1.st_atim, s0.st_atim));

    pause_a_little();
    check("chmod", fchmod(fd, 0600) == 0 && fstat(fd, &s2) == 0);
    check("a chmod: ctime", after(s2.st_ctim, s1.st_ctim));
    check("a chmod: not mtime", same(s2.st_mtim, s1.st_mtim));

    struct timespec ts[2] = { { 1600000000, 1 }, { 1600000001, 2 } };
    pause_a_little();
    check("futimens", futimens(fd, ts) == 0 && fstat(fd, &s1) == 0);
    check("atime to the nanosecond", s1.st_atim.tv_sec == 1600000000 && s1.st_atim.tv_nsec == 1);
    check("mtime to the nanosecond", s1.st_mtim.tv_sec == 1600000001 && s1.st_mtim.tv_nsec == 2);
    check("futimens: ctime now", after(s1.st_ctim, s2.st_ctim));

    struct timespec om[2] = { { 0, UTIME_OMIT }, { 1700000000, 5 } };
    check("UTIME_OMIT", futimens(fd, om) == 0 && fstat(fd, &s2) == 0);
    check("atime left", same(s2.st_atim, s1.st_atim) && s2.st_mtim.tv_sec == 1700000000 && s2.st_mtim.tv_nsec == 5);
    struct timespec both[2] = { { 0, UTIME_OMIT }, { 0, UTIME_OMIT } };
    pause_a_little();
    check("both omitted", futimens(fd, both) == 0 && fstat(fd, &s1) == 0 && same(s1.st_ctim, s2.st_ctim));
    struct timespec badns[2] = { { 0, 1000000000 }, { 0, 0 } };
    errno = 0;
    check("a bad nanosecond count: EINVAL", futimens(fd, badns) == -1 && errno == EINVAL);
    struct timespec old[2] = { { -1, 0 }, { -1, 0 } };
    check("before 1970", futimens(fd, old) == 0 && fstat(fd, &s1) == 0 && s1.st_mtime == -1 && s1.st_atime == -1);
    struct timespec nowts[2] = { { 0, UTIME_NOW }, { 0, UTIME_NOW } };
    check("UTIME_NOW", futimens(fd, nowts) == 0 && fstat(fd, &s1) == 0 && s1.st_mtime >= now - 5 && s1.st_atime >= now - 5);

    /* relatime: an atime before the mtime moves on a read */
    struct timespec ra[2] = { { 1600000000, 0 }, { 0, UTIME_NOW } };
    char c;
    check("atime set back", futimens(fd, ra) == 0);
    check("read", pread(fd, &c, 1, 0) == 1 && fstat(fd, &s1) == 0);
    struct statvfs sv;
    struct statfs sf;
    if (statvfs(d, &sv) == 0 && !(sv.f_flag & ST_NOATIME) &&    /* (a noatime mount: never) */
        statfs(d, &sf) == 0 && sf.f_type != 0x65735546)         /* (FUSE: the server's, if any) */
        check("a read: atime", s1.st_atime >= now - 5);
    close(fd);

    /* the directory, a link, a rename */
    check("stat dir", stat(d, &ds0) == 0 && stat(f, &s0) == 0);
    pause_a_little();
    check("link", link(f, g) == 0 && stat(d, &ds1) == 0 && stat(f, &s1) == 0);
    check("an entry made: the directory's mtime, ctime", after(ds1.st_mtim, ds0.st_mtim) && after(ds1.st_ctim, ds0.st_ctim));
    check("a link: the file's ctime", after(s1.st_ctim, s0.st_ctim));
    check("a link: not its mtime", same(s1.st_mtim, s0.st_mtim));
    pause_a_little();
    check("rename", rename(g, h) == 0 && stat(h, &s2) == 0);
    check("a rename: the file's ctime", after(s2.st_ctim, s1.st_ctim) && same(s2.st_mtim, s1.st_mtim));
    pause_a_little();
    check("unlink", unlink(h) == 0 && stat(d, &ds0) == 0);
    check("an entry removed: the directory's mtime", after(ds0.st_mtim, ds1.st_mtim));

    /* (and a long name, read back whole by readdir: names of 64 or more
       were cut on a disk's directories) */
    char longname[201], lp[600];
    memset(longname, 'n', 200);
    longname[200] = 0;
    snprintf(lp, sizeof lp, "%s/%s", d, longname);
    int lf = open(lp, O_CREAT | O_WRONLY, 0644);
    int found = 0;
    DIR *dp = lf >= 0 ? opendir(d) : 0;
    for (struct dirent *e; dp && (e = readdir(dp));)
        found |= strcmp(e->d_name, longname) == 0;
    if (dp)
        closedir(dp);
    check("a 200-byte name read back whole", found);
    if (lf >= 0)
        close(lf);
    unlink(lp);

    unlink(f);
    rmdir(d);
    if (!bad)
        printf("fstimetest: ok\n");
    return bad;
}

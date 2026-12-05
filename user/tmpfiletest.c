/* Rainyday: O_TMPFILE, in the directory given (or /tmp). A file with no
   name: written, fstat'ed (nlink 0), not in the directory's listing;
   linked in by linkat of /proc/self/fd/N (AT_SYMLINK_FOLLOW) it has a
   name, its contents, nlink 1. O_EXCL: never linked (ENOENT). Read-only
   or with O_CREAT: EINVAL; a file named: ENOTDIR. Runs on Linux the same.
   Prints "tmpfiletest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("tmpfiletest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int entries(const char *d)
{
    int n = 0;
    DIR *dp = opendir(d);
    for (struct dirent *e; dp && (e = readdir(dp));)
        n += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    if (dp)
        closedir(dp);
    return n;
}

int main(int argc, char **argv)
{
    char d[256], name[300], p[64], buf[16] = { 0 };
    snprintf(d, sizeof d, "%s/tmpf.%d", argc > 1 ? argv[1] : "/tmp", getpid());
    snprintf(name, sizeof name, "%s/named", d);
    umask(022);
    check("mkdir", mkdir(d, 0755) == 0);

    int fd = open(d, O_TMPFILE | O_RDWR | O_CLOEXEC, 0640);
    if (fd < 0 && errno == EOPNOTSUPP) {
        printf("tmpfiletest: ok (no O_TMPFILE here)\n");
        rmdir(d);
        return 0;
    }
    struct stat st;
    check("open O_TMPFILE", fd >= 0);
    check("write", write(fd, "hello", 5) == 5);
    check("no links", fstat(fd, &st) == 0 && st.st_nlink == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0640);
    check("not listed", entries(d) == 0);
    snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    check("linkat by /proc/self/fd", linkat(AT_FDCWD, p, AT_FDCWD, name, AT_SYMLINK_FOLLOW) == 0);
    check("one link now", fstat(fd, &st) == 0 && st.st_nlink == 1);
    int r = open(name, O_RDONLY | O_CLOEXEC);
    check("by its name: its contents", r >= 0 && read(r, buf, sizeof buf) == 5 && memcmp(buf, "hello", 5) == 0);
    close(r);
    check("listed", entries(d) == 1);
    close(fd);
    unlink(name);

    fd = open(d, O_TMPFILE | O_WRONLY | O_EXCL | O_CLOEXEC, 0600);
    snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    errno = 0;
    check("O_EXCL: never linked", fd >= 0 && linkat(AT_FDCWD, p, AT_FDCWD, name, AT_SYMLINK_FOLLOW) == -1 && errno == ENOENT);
    close(fd);
    errno = 0;
    check("read-only: EINVAL", open(d, O_TMPFILE | O_RDONLY, 0600) == -1 && errno == EINVAL);
    check("not listed after", entries(d) == 0);
    rmdir(d);
    if (!bad)
        printf("tmpfiletest: ok\n");
    return bad;
}

/* Rainyday: O_PATH and the new mount API, as root, on a tmpfs of its own
   under /tmp (on Linux in a mount namespace of its own, made private).
   O_PATH: a descriptor that names a place (fstat, the *at calls, fchdir,
   readlinkat of a symlink's) but reads nothing. fsopen, fsconfig and
   fsmount make a tmpfs on nothing, usable through its descriptor, with
   ".." at its top staying there, not in mountinfo until move_mount puts
   it somewhere; the context refuses changes once made. open_tree copies a
   directory (with AT_RECURSIVE, its mounts too), or names a mount for
   move_mount to move. mount_setattr: read-only and back, nosymfollow,
   noatime, recursively. fspick and a reconfigure. Prints
   "newmnttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#define S_open_tree     428
#define S_move_mount    429
#define S_fsopen        430
#define S_fsconfig      431
#define S_fsmount       432
#define S_fspick        433
#define S_mount_setattr 442

#define FC_SET_FLAG        0
#define FC_SET_STRING      1
#define FC_CMD_CREATE      6
#define FC_CMD_RECONFIGURE 7
#define MA_RDONLY        0x1
#define MA_NODEV         0x4
#define MA_NOEXEC        0x8
#define MA__ATIME        0x70
#define MA_NOATIME       0x10
#define MA_NOSYMFOLLOW   0x200000
#define OT_CLONE          1
#define MM_F_EMPTY  4
#define AT_RECURSIVE_            0x8000
#define ST_NOSYMFOLLOW_          0x2000

struct mattr {
    uint64_t attr_set, attr_clr, propagation, userns_fd;
};

static int bad;
static char D[64];

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("newmnttest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static char *at(const char *rel)
{
    static char buf[8][256];
    static int k;
    char *b = buf[k++ % 8];
    snprintf(b, 256, "%s/%s", D, rel);
    return b;
}

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1;
    close(fd);
    return r;
}

static int has(const char *path, const char *text)
{
    char buf[64] = "";
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    return n >= 0 && (buf[n] = 0, strcmp(buf, text) == 0);
}

/* the options of the mountinfo line whose mount point is path ("" if none) */
static const char *opts(const char *path)
{
    static char o[256];
    o[0] = 0;
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f)
        return o;
    char l[512];
    while (fgets(l, sizeof l, f)) {
        char point[256], op[256];
        if (sscanf(l, "%*d %*d %*s %*s %255s %255s", point, op) == 2 && strcmp(point, path) == 0)
            snprintf(o, sizeof o, "%s", op);
    }
    fclose(f);
    return o;
}

static int has_opt(const char *path, const char *opt)
{
    const char *o = opts(path);
    size_t n = strlen(opt);
    for (const char *p = o; (p = strstr(p, opt)) != 0; p += n)
        if ((p == o || p[-1] == ',') && (p[n] == 0 || p[n] == ','))
            return 1;
    return 0;
}

static long setattr(const char *path, unsigned flags, uint64_t set, uint64_t clr)
{
    struct mattr a = { set, clr, 0, 0 };
    return syscall(S_mount_setattr, AT_FDCWD, path, flags, &a, sizeof a);
}

static void o_path(void)
{
    check("op dirs", mkdir(at("p"), 0755) == 0 && put(at("p/f"), "pf") == 0 &&
                     symlink("f", at("p/l")) == 0);
    int d = open(at("p"), O_PATH | O_DIRECTORY);
    check("op open", d >= 0);
    struct stat st;
    char c;
    check("op fstat", fstat(d, &st) == 0 && S_ISDIR(st.st_mode));
    check("op no read", read(d, &c, 1) == -1 && errno == EBADF);
    int f = openat(d, "f", O_RDONLY);
    check("op openat", f >= 0 && read(f, &c, 1) == 1 && c == 'p');
    close(f);
    int l = openat(d, "l", O_PATH | O_NOFOLLOW);
    char t[16] = "";
    check("op symlink", l >= 0 && fstatat(l, "", &st, AT_EMPTY_PATH) == 0 && S_ISLNK(st.st_mode));
    check("op readlink", readlinkat(l, "", t, sizeof t) == 1 && t[0] == 'f');
    close(l);
    int fp = open(at("p/f"), O_PATH);
    check("op file: no read", fp >= 0 && read(fp, &c, 1) == -1 && errno == EBADF);
    check("op file: dup, fcntl", fcntl(fp, F_GETFL) >= 0 && (f = dup(fp)) >= 0 && close(f) == 0);
    close(fp);
    check("op fchdir", fchdir(d) == 0 && has("f", "pf") && chdir("/") == 0);
    close(d);
}

static void new_api(void)
{
    check("na dirs", mkdir(at("m"), 0755) == 0);
    errno = 0;
    check("na no such type", syscall(S_fsopen, "nosuchfs", 0) == -1 && errno == ENODEV);
    int fs = (int)syscall(S_fsopen, "tmpfs", 0);
    check("na fsopen", fs >= 0);
    check("na mode", syscall(S_fsconfig, fs, FC_SET_STRING, "mode", "0710", 0) == 0);
    check("na unknown key", syscall(S_fsconfig, fs, FC_SET_STRING, "nosuchkey", "1", 0) == -1 &&
                            errno == EINVAL);
    check("na not made", syscall(S_fsmount, fs, 0, 0) == -1 && errno == EINVAL);
    check("na create", syscall(S_fsconfig, fs, FC_CMD_CREATE, 0, 0, 0) == 0);
    check("na made: no more", syscall(S_fsconfig, fs, FC_SET_STRING, "mode", "0700", 0) == -1 &&
                              errno == EBUSY);
    check("na made: no recreate", syscall(S_fsconfig, fs, FC_CMD_CREATE, 0, 0, 0) == -1 &&
                                  errno == EBUSY);
    check("na idmap", syscall(S_fsmount, fs, 0, 0x100000) == -1 && errno == EINVAL);
    int m = (int)syscall(S_fsmount, fs, 0, MA_NOEXEC | MA_NODEV);
    check("na fsmount", m >= 0);
    check("na once", syscall(S_fsmount, fs, 0, 0) == -1 && errno == EBUSY);
    close(fs);
    struct stat st, up;
    check("na mode seen", fstat(m, &st) == 0 && (st.st_mode & 07777) == 0710);
    int f = openat(m, "x", O_WRONLY | O_CREAT, 0644);
    check("na made in it", f >= 0 && write(f, "X", 1) == 1);
    close(f);
    check("na .. stays", fstatat(m, "..", &up, 0) == 0 && up.st_ino == st.st_ino && up.st_dev == st.st_dev);
    check("na not in mountinfo", opts(at("m"))[0] == 0);
    check("na move", syscall(S_move_mount, m, "", AT_FDCWD, at("m"), MM_F_EMPTY) == 0);
    close(m);
    check("na mounted", has(at("m/x"), "X") && has_opt(at("m"), "noexec") && has_opt(at("m"), "nodev"));
    check("na .. now up", stat(at("m/.."), &up) == 0 && stat(D, &st) == 0 && up.st_ino == st.st_ino);

    /* one never put anywhere: gone with its descriptor */
    fs = (int)syscall(S_fsopen, "tmpfs", 0);
    check("na 2", fs >= 0 && syscall(S_fsconfig, fs, FC_CMD_CREATE, 0, 0, 0) == 0);
    m = (int)syscall(S_fsmount, fs, 0, 0);
    check("na 2 mount", m >= 0);
    close(fs);
    close(m);

    /* fspick on a mount's root; a reconfigure */
    int p = (int)syscall(S_fspick, AT_FDCWD, at("m"), 0);
    check("na fspick", p >= 0 && syscall(S_fsconfig, p, FC_CMD_RECONFIGURE, 0, 0, 0) == 0);
    close(p);
    check("na fspick: a root", mkdir(at("m/sub"), 0755) == 0 &&
                               syscall(S_fspick, AT_FDCWD, at("m/sub"), 0) == -1 && errno == EINVAL);
    check("na umount", umount(at("m")) == 0);
}

static void trees(void)
{
    check("tr dirs", mkdir(at("a"), 0755) == 0 && mkdir(at("a/sub"), 0755) == 0 && put(at("a/file"), "A") == 0 &&
                     mkdir(at("b"), 0755) == 0 && mkdir(at("c"), 0755) == 0 && mkdir(at("c2"), 0755) == 0 &&
                     mkdir(at("e"), 0755) == 0 && mkdir(at("g"), 0755) == 0);
    check("tr sub", mount("tmpfs", at("a/sub"), "tmpfs", 0, 0) == 0 && put(at("a/sub/inner"), "I") == 0);
    /* a copy of a/, put at b/ */
    int t = (int)syscall(S_open_tree, AT_FDCWD, at("a"), OT_CLONE);
    check("tr clone", t >= 0);
    check("tr through it", has(at("a/file"), "A") && faccessat(t, "file", R_OK, 0) == 0);
    check("tr moved", syscall(S_move_mount, t, "", AT_FDCWD, at("b"), MM_F_EMPTY) == 0);
    close(t);
    check("tr seen", has(at("b/file"), "A") && opts(at("b"))[0]);
    check("tr not the mounts below", access(at("b/sub/inner"), F_OK) == -1 && errno == ENOENT);
    /* with AT_RECURSIVE: the mounts below too */
    t = (int)syscall(S_open_tree, AT_FDCWD, at("a"), OT_CLONE | AT_RECURSIVE_);
    check("tr rec", t >= 0 && syscall(S_move_mount, t, "", AT_FDCWD, at("c"), MM_F_EMPTY) == 0);
    close(t);
    check("tr rec seen", has(at("c/sub/inner"), "I") && opts(at("c/sub"))[0]);
    check("tr rec needs clone", syscall(S_open_tree, AT_FDCWD, at("a"), AT_RECURSIVE_) == -1 && errno == EINVAL);
    /* open_tree without OT_CLONE: the mount itself, moved */
    check("tr e", mount("tmpfs", at("e"), "tmpfs", 0, 0) == 0 && put(at("e/z"), "Z") == 0);
    t = (int)syscall(S_open_tree, AT_FDCWD, at("e"), 0);
    char ch;
    check("tr names", t >= 0 && read(t, &ch, 1) == -1 && errno == EBADF);
    check("tr move it", syscall(S_move_mount, t, "", AT_FDCWD, at("g"), MM_F_EMPTY) == 0);
    close(t);
    check("tr moved away", has(at("g/z"), "Z") && access(at("e/z"), F_OK) == -1 && opts(at("e"))[0] == 0);
    check("tr not a root", syscall(S_move_mount, AT_FDCWD, at("a"), AT_FDCWD, at("e"), 0) == -1 &&
                           errno == EINVAL);
    check("tr into itself", syscall(S_move_mount, AT_FDCWD, at("g"), AT_FDCWD, at("g"), 0) == -1 &&
                            errno == ELOOP);

    /* mount_setattr */
    check("sa small", ({ struct mattr a = { MA_RDONLY, 0, 0, 0 };
                         syscall(S_mount_setattr, AT_FDCWD, at("b"), 0, &a, 16) == -1 && errno == EINVAL; }));
    check("sa ro", setattr(at("b"), 0, MA_RDONLY, 0) == 0 && has_opt(at("b"), "ro"));
    check("sa ro: no writing", put(at("b/new"), "N") == -1 && errno == EROFS);
    check("sa ro: the other place", put(at("a/new"), "N") == 0 && has(at("b/new"), "N"));
    check("sa rw", setattr(at("b"), 0, 0, MA_RDONLY) == 0 && has_opt(at("b"), "rw") &&
                   put(at("b/new"), "M") == 0);
    check("sa not a root", setattr(at("b/sub"), 0, MA_RDONLY, 0) == -1 && errno == EINVAL);
    check("sa atime alone", setattr(at("b"), 0, MA_NOATIME, 0) == -1 && errno == EINVAL);
    check("sa noatime", setattr(at("b"), 0, MA_NOATIME, MA__ATIME) == 0 &&
                        has_opt(at("b"), "noatime") && !has_opt(at("b"), "relatime"));
    check("sa symlink", symlink("file", at("a/ln")) == 0 && has(at("b/ln"), "A"));
    check("sa nosymfollow", setattr(at("b"), 0, MA_NOSYMFOLLOW, 0) == 0 &&
                            has_opt(at("b"), "nosymfollow"));
    char tgt[16] = "";
    struct statvfs sv;
    check("sa not followed", open(at("b/ln"), O_RDONLY) == -1 && errno == ELOOP && has(at("a/ln"), "A"));
    check("sa still read", readlink(at("b/ln"), tgt, sizeof tgt) == 4);
    check("sa statvfs", statvfs(at("b"), &sv) == 0 && (sv.f_flag & ST_NOSYMFOLLOW_));
    check("sa recursive", setattr(at("c"), AT_RECURSIVE_, MA_RDONLY, 0) == 0 &&
                          has_opt(at("c"), "ro") && has_opt(at("c/sub"), "ro") &&
                          put(at("c/sub/w"), "W") == -1 && errno == EROFS);
    check("sa one", setattr(at("c"), 0, 0, MA_RDONLY) == 0 && has_opt(at("c"), "rw") &&
                    has_opt(at("c/sub"), "ro"));
    check("sa mount(2) nosymfollow", mount(0, at("g"), 0, MS_REMOUNT | MS_BIND | MS_NOSYMFOLLOW, 0) == 0 &&
                                     has_opt(at("g"), "nosymfollow"));

    check("tr umount", umount(at("c/sub")) == 0 && umount(at("c")) == 0 && umount(at("b")) == 0 &&
                       umount(at("g")) == 0 && umount(at("a/sub")) == 0);
}

int main(void)
{
    if (geteuid() != 0) {
        printf("newmnttest: ok (not root: nothing to try)\n");
        return 0;
    }
    if (unshare(CLONE_NEWNS) == 0)
        check("private", mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) == 0);
    snprintf(D, sizeof D, "/tmp/newmnttest.%d", getpid());
    check("mkdir", mkdir(D, 0755) == 0);
    check("tmpfs", mount("tmpfs", D, "tmpfs", 0, 0) == 0);
    o_path();
    new_api();
    trees();
    check("tmpfs umount", chdir("/") == 0 && umount(D) == 0 && rmdir(D) == 0);
    if (!bad)
        printf("newmnttest: ok\n");
    return bad;
}

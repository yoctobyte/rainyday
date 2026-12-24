/* Rainyday: extended attributes, in the directory given (or /tmp). user.*
   on files and directories: set, get, list, remove, the flags, sizes and
   names; symlinks (l* forms) and descriptors (f* forms); the *xattrat
   calls; permissions; trusted.* and security.* (as root, and as another
   user); security.capability's form; none on /proc. Given a directory, it
   leaves a file with attributes there (xattr.keep: user.keep = "kept",
   and user.big, 3000 bytes of 'b' (600 with small blocks)), for the host to look at, and reads
   (and changes) user.host on xattr.host if the host made one. Prints
   "xattrtest: ok". */
#define _GNU_SOURCE
#include <endian.h>
#include <errno.h>
#include <grp.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("xattrtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

/* the names in a list, as one string "a,b," */
static void names(const char *list, long n, char *out, size_t outn)
{
    out[0] = 0;
    for (long at = 0; at < n; at += (long)strlen(list + at) + 1) {
        strncat(out, list + at, outn - strlen(out) - 2);
        strcat(out, ",");
    }
}

static int has(const char *path, const char *name)
{
    char list[4096], all[4096];
    long n = listxattr(path, list, sizeof list);
    names(list, n > 0 ? n : 0, all, sizeof all);
    char want[300];
    snprintf(want, sizeof want, "%s,", name);
    return strstr(all, want) != 0;
}

struct xattr_args_k {
    unsigned long long value;
    unsigned size, flags;
};

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char f[256], d[256], l[256], keep[256];
    snprintf(f, sizeof f, "%s/xattr.%d", dir, getpid());
    snprintf(d, sizeof d, "%s/xattr.d.%d", dir, getpid());
    snprintf(l, sizeof l, "%s/xattr.l.%d", dir, getpid());
    snprintf(keep, sizeof keep, "%s/xattr.keep", dir);
    int fd = open(f, O_RDWR | O_CREAT | O_TRUNC, 0644);
    check("create", fd >= 0);
    char v[256];

    /* set, get, sizes */
    check("set", setxattr(f, "user.a", "hello", 5, 0) == 0);
    check("get", getxattr(f, "user.a", v, sizeof v) == 5 && memcmp(v, "hello", 5) == 0);
    check("size only", getxattr(f, "user.a", 0, 0) == 5);
    check("too small", getxattr(f, "user.a", v, 3) == -1 && errno == ERANGE);
    check("replace", setxattr(f, "user.a", "bye", 3, XATTR_REPLACE) == 0 &&
                     getxattr(f, "user.a", v, sizeof v) == 3 && memcmp(v, "bye", 3) == 0);
    check("create exists", setxattr(f, "user.a", "x", 1, XATTR_CREATE) == -1 && errno == EEXIST);
    check("replace missing", setxattr(f, "user.b", "x", 1, XATTR_REPLACE) == -1 && errno == ENODATA);
    check("bad flags", setxattr(f, "user.b", "x", 1, 4) == -1 && errno == EINVAL);
    check("empty value", setxattr(f, "user.empty", "", 0, 0) == 0 && getxattr(f, "user.empty", v, sizeof v) == 0);
    check("missing", getxattr(f, "user.none", v, sizeof v) == -1 && errno == ENODATA);
    char big[260];
    memset(big, 'n', 256);
    big[256] = 0;
    memcpy(big, "user.", 5);
    check("long name", setxattr(f, big, "x", 1, 0) == -1 && errno == ERANGE);
    big[255] = 0;
    check("longest name", setxattr(f, big, "x", 1, 0) == 0 && getxattr(f, big, v, sizeof v) == 1);
    removexattr(f, big);
    check("empty name", setxattr(f, "", "x", 1, 0) == -1 && errno == ERANGE);
    check("unknown namespace", setxattr(f, "foo.bar", "x", 1, 0) == -1 && errno == EOPNOTSUPP);
    check("bare prefix", getxattr(f, "user.", v, sizeof v) == -1 && errno == EINVAL);
    static char huge[65537];
    check("too big", setxattr(f, "user.huge", huge, sizeof huge, 0) == -1 && errno == E2BIG);
    struct statfs sf;
    if (statfs(dir, &sf) == 0 && sf.f_type == 0x01021994) {      /* tmpfs: room for the largest */
        memset(huge, 'h', 65536);
        check("largest", setxattr(f, "user.huge", huge, 65536, 0) == 0 &&
                         getxattr(f, "user.huge", 0, 0) == 65536);
        removexattr(f, "user.huge");
    }

    /* list, remove */
    char list[4096], all[4096];
    long n = listxattr(f, list, sizeof list);
    names(list, n, all, sizeof all);
    check("list", n > 0 && strstr(all, "user.a,") && strstr(all, "user.empty,"));
    check("list size", listxattr(f, 0, 0) == n);
    check("list too small", listxattr(f, list, 3) == -1 && errno == ERANGE);
    check("remove", removexattr(f, "user.a") == 0 && getxattr(f, "user.a", v, sizeof v) == -1 &&
                    errno == ENODATA);
    check("remove missing", removexattr(f, "user.a") == -1 && errno == ENODATA);
    check("gone from list", !has(f, "user.a") && has(f, "user.empty"));
    check("missing file", getxattr("/no/such/file", "user.a", v, sizeof v) == -1 && errno == ENOENT);

    /* descriptors */
    check("fset", fsetxattr(fd, "user.fd", "by fd", 5, 0) == 0);
    check("fget", fgetxattr(fd, "user.fd", v, sizeof v) == 5 && memcmp(v, "by fd", 5) == 0);
    check("flist", flistxattr(fd, list, sizeof list) > 0 && has(f, "user.fd"));
    check("fremove", fremovexattr(fd, "user.fd") == 0 && !has(f, "user.fd"));
    check("bad fd", fgetxattr(999, "user.fd", v, sizeof v) == -1 && errno == EBADF);
    int pfd[2];
    if (pipe(pfd) == 0) {
        check("pipe", fsetxattr(pfd[0], "user.p", "x", 1, 0) == -1 && errno == EPERM);
        check("pipe get", fgetxattr(pfd[0], "user.p", v, sizeof v) == -1 && errno == ENODATA);
        check("pipe list", flistxattr(pfd[0], list, sizeof list) == 0);
        close(pfd[0]);
        close(pfd[1]);
    }

    /* a directory; a symlink: followed, and not (user.* is not for links) */
    check("mkdir", mkdir(d, 0755) == 0);
    check("dir", setxattr(d, "user.d", "dir", 3, 0) == 0 && getxattr(d, "user.d", v, sizeof v) == 3);
    check("symlink", symlink(f, l) == 0);
    check("followed", setxattr(l, "user.via", "link", 4, 0) == 0 && getxattr(f, "user.via", v, sizeof v) == 4);
    check("link itself", lsetxattr(l, "user.x", "x", 1, 0) == -1 && errno == EPERM);
    check("link get", lgetxattr(l, "user.via", v, sizeof v) == -1 && errno == ENODATA);

    /* the *xattrat calls */
    struct xattr_args_k a = { (unsigned long long)(unsigned long)"at!", 3, 0 };
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    const char *base = strrchr(f, '/') + 1;
    long r = syscall(463, dfd, base, 0, "user.at", &a, sizeof a);
    if (r == -1 && errno == ENOSYS) {
        printf("xattrtest: (no *xattrat here)\n");
    } else {
        check("setxattrat", r == 0);
        char got[16] = "";
        a = (struct xattr_args_k){ (unsigned long long)(unsigned long)got, sizeof got, 0 };
        check("getxattrat", syscall(464, dfd, base, 0, "user.at", &a, sizeof a) == 3 && memcmp(got, "at!", 3) == 0);
        check("getxattrat by fd", syscall(464, fd, "", AT_EMPTY_PATH, "user.at", &a, sizeof a) == 3);
        check("getxattrat no empty", syscall(464, fd, "", 0, "user.at", &a, sizeof a) == -1 && errno == ENOENT);
        check("listxattrat", syscall(465, dfd, base, 0, list, sizeof list) > 0);
        check("xattrat flags", syscall(465, dfd, base, 0x1, list, sizeof list) == -1 && errno == EINVAL);
        a.flags = 1;
        check("getxattrat args flags", syscall(464, dfd, base, 0, "user.at", &a, sizeof a) == -1 && errno == EINVAL);
        check("args size", syscall(464, dfd, base, 0, "user.at", &a, 8) == -1 && errno == EINVAL);
        check("removexattrat", syscall(466, dfd, base, 0, "user.at") == 0 && !has(f, "user.at"));
    }
    close(dfd);

    /* none on /proc */
    check("proc", getxattr("/proc/self/status", "user.x", v, sizeof v) == -1 && errno == EOPNOTSUPP);
    check("proc list", listxattr("/proc/self/status", list, sizeof list) == 0);

    /* trusted.* and security.*, as root and then as someone else */
    if (geteuid() == 0) {
        check("trusted", setxattr(f, "trusted.t", "root", 4, 0) == 0 && has(f, "trusted.t"));
        check("security", setxattr(f, "security.s", "sec", 3, 0) == 0);
        struct vfs_cap_data caps = { htole32(VFS_CAP_REVISION_2 | VFS_CAP_FLAGS_EFFECTIVE), { { htole32(1u << 10), 0 }, { 0, 0 } } };
        check("caps", setxattr(f, "security.capability", &caps, XATTR_CAPS_SZ_2, 0) == 0 &&
                      getxattr(f, "security.capability", v, sizeof v) == XATTR_CAPS_SZ_2);
        check("caps form", setxattr(f, "security.capability", "nonsense", 8, 0) == -1 && errno == EINVAL);
        struct { unsigned magic; struct { unsigned p, i; } d[2]; unsigned rootid; } v3 =
            { htole32(VFS_CAP_REVISION_3), { { htole32(1u << 12), 0 }, { 0, 0 } }, 0 };
        check("caps v3", setxattr(f, "security.capability", &v3, sizeof v3, 0) == 0 &&
                         getxattr(f, "security.capability", v, sizeof v) == XATTR_CAPS_SZ_2);
        removexattr(f, "security.capability");      /* (it would drop the s-bits' meaning) */
        chmod(f, 0640);
        int pipefd[2];
        if (pipe(pipefd) < 0)
            return 1;
        pid_t pid = fork();
        if (pid == 0) {
            close(pipefd[0]);
            if (setgroups(0, 0) || setgid(1000) || setuid(1000))
                _exit(9);
            int e[8];
            char w[8];
            errno = 0;
            e[0] = getxattr(f, "trusted.t", w, sizeof w) == -1 ? errno : 0;
            e[1] = setxattr(f, "trusted.u", "x", 1, 0) == -1 ? errno : 0;
            e[2] = has(f, "trusted.t");
            e[3] = getxattr(f, "user.empty", w, sizeof w) == -1 ? errno : 0;      /* no read: 0640 */
            e[4] = setxattr(f, "security.s", "x", 1, 0) == -1 ? errno : 0;
            e[5] = setxattr(d, "user.d", "x", 1, 0) == -1 ? errno : 0;             /* no write: 0755 */
            e[6] = getxattr(d, "user.d", w, sizeof w);
            e[7] = getxattr(f, "security.s", w, sizeof w) == -1 ? errno : 0;
            if (write(pipefd[1], e, sizeof e) != sizeof e)
                _exit(8);
            _exit(0);
        }
        close(pipefd[1]);
        int e[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
        if (read(pipefd[0], e, sizeof e) != sizeof e)
            e[0] = -2;
        close(pipefd[0]);
        waitpid(pid, 0, 0);
        check("trusted hidden", e[0] == ENODATA && e[1] == EPERM && e[2] == 0);
        check("user needs read", e[3] == EACCES);
        if (e[3] != EACCES)
            printf("xattrtest: as another: %d %d %d %d %d %d %d %d\n", e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
        check("security needs a capability", e[4] == EPERM);
        check("user needs write", e[5] == EACCES && e[6] == 3);
        check("security readable", e[7] == EACCES || e[7] == 0);
        if (e[7] != EACCES && e[7] != 0)
            printf("xattrtest: security read as another: %d\n", e[7]);
    }

    /* one the host made (tools/disktest.sh), if it is there */
    char host[256];
    snprintf(host, sizeof host, "%s/xattr.host", dir);
    if (argc > 1 && access(host, F_OK) == 0) {
        long hn = getxattr(host, "user.host", v, sizeof v);
        check("made on the host", hn == 16 && memcmp(v, "made on the host", 16) == 0);
        check("host's changed", setxattr(host, "user.host", "changed here", 12, XATTR_REPLACE) == 0 &&
                                getxattr(host, "user.host", v, sizeof v) == 12);
    }

    /* the one left for the host */
    if (argc > 1) {
        unlink(keep);
        int k = open(keep, O_RDWR | O_CREAT | O_TRUNC, 0644);
        struct statfs kf;
        int bigsz = statfs(dir, &kf) == 0 && kf.f_bsize >= 4096 ? 3000 : 600;   /* (in one block) */
        memset(huge, 'b', (size_t)bigsz);
        check("keep", k >= 0 && fsetxattr(k, "user.keep", "kept", 4, 0) == 0 &&
                      fsetxattr(k, "user.big", huge, (size_t)bigsz, 0) == 0);
        /* more than a block holds: no room (as on Linux) */
        if (statfs(dir, &kf) == 0 && kf.f_type == 0xEF53) {
            static char over[8192];
            check("no room", fsetxattr(k, "user.over", over, kf.f_bsize, 0) == -1 && errno == ENOSPC);
        }
        close(k);
    }

    close(fd);
    unlink(l);
    rmdir(d);
    unlink(f);
    if (!bad)
        printf("xattrtest: ok\n");
    return bad;
}

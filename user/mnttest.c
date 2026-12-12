/* Rainyday: mounts, as root, on a tmpfs of its own under /tmp. On Linux it
   runs in a mount namespace of its own (made private), so the host's mounts
   are not touched; where there are no mount namespaces it works in the
   only one, and unmounts what it mounted.
   Bind mounts: a directory seen in a second place (the same inodes; ".."
   and getcwd by the place it is seen at), a file onto a file, MS_REC with
   the mounts below (a file bound onto a file too), read-only by a remount of the bind alone; nosuid,
   noexec and nodev; rename and link across mounts (EXDEV); a mount point
   cannot go (EBUSY), nor a mount in use, unless detached (MNT_DETACH);
   MS_MOVE; /proc/self/mountinfo; statfs's flags; propagation flags taken;
   proc mounted twice. Prints "mnttest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static char D[64];

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("mnttest: FAIL %s (errno %d)\n", what, errno);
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

/* the mountinfo line whose mount point is path */
static int mountinfo(const char *path, char *line, size_t n)
{
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f)
        return 0;
    char l[512];
    int found = 0;
    while (fgets(l, sizeof l, f)) {
        char root[256], point[256];
        if (sscanf(l, "%*d %*d %*s %255s %255s", root, point) == 2 && strcmp(point, path) == 0) {
            snprintf(line, n, "%s", l);
            found = 1;              /* (the last: the top one) */
        }
    }
    fclose(f);
    return found;
}

/* as uid 1000: run prog, its exit status (or 200 + errno of the exec) */
static int run_as_user(const char *prog)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(1000) || setuid(1000))
            _exit(99);
        execl(prog, prog, "euid", (char *)0);
        _exit(200 + errno);
    }
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int copy_self(const char *to, mode_t mode)
{
    int in = open("/proc/self/exe", O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char buf[65536];
    ssize_t k;
    while (in >= 0 && out >= 0 && (k = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)k) != k)
            return -1;
    close(in);
    close(out);
    return in >= 0 && out >= 0 ? chmod(to, mode) : -1;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "euid") == 0)
        return geteuid() == 0 ? 0 : 1;      /* 0: it ran as root (set-user-id) */
    if (geteuid() != 0) {
        printf("mnttest: ok (not root: nothing to try)\n");
        return 0;
    }
    /* a mount namespace of its own, where there are such; nothing shared */
    if (unshare(CLONE_NEWNS) == 0)
        check("private", mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) == 0);
    snprintf(D, sizeof D, "/tmp/mnttest.%d", getpid());
    check("mkdir", mkdir(D, 0755) == 0);
    check("tmpfs", mount("tmpfs", D, "tmpfs", 0, 0) == 0);
    check("dirs", mkdir(at("a"), 0755) == 0 && mkdir(at("b"), 0755) == 0 && mkdir(at("c"), 0755) == 0 &&
                  mkdir(at("a/sub"), 0755) == 0 && put(at("a/file"), "A") == 0 && put(at("f1"), "one") == 0 &&
                  put(at("f2"), "two") == 0);

    /* a bind mount: the same directory in a second place */
    check("bind", mount(at("a"), at("b"), 0, MS_BIND, 0) == 0);
    check("seen", has(at("b/file"), "A"));
    struct stat sa, sb;
    check("same inode", stat(at("a"), &sa) == 0 && stat(at("b"), &sb) == 0 && sa.st_ino == sb.st_ino &&
                        sa.st_dev == sb.st_dev);
    check("made through it", put(at("b/new"), "N") == 0 && has(at("a/new"), "N"));
    char cwd[256];
    check("getcwd", chdir(at("b/sub")) == 0 && getcwd(cwd, sizeof cwd) && strcmp(cwd, at("b/sub")) == 0);
    check("dotdot", chdir("../..") == 0 && getcwd(cwd, sizeof cwd) && strcmp(cwd, D) == 0);
    check("dotdot in a path", stat(at("b/sub/../../f1"), &sa) == 0);
    char line[512];
    check("mountinfo", mountinfo(at("b"), line, sizeof line) && strstr(line, " /a ") != 0);
    check("rename across", rename(at("b/new"), at("c/new")) == -1 && errno == EXDEV);
    check("link across", link(at("b/new"), at("c/new")) == -1 && errno == EXDEV);
    check("rename inside", rename(at("b/new"), at("b/new2")) == 0 && has(at("a/new2"), "N"));
    check("rmdir a mount point", rmdir(at("b")) == -1 && errno == EBUSY);

    /* read-only, the bind alone */
    check("remount ro", mount(0, at("b"), 0, MS_REMOUNT | MS_BIND | MS_RDONLY, 0) == 0);
    check("ro write", open(at("b/file"), O_WRONLY) == -1 && errno == EROFS);
    check("ro create", open(at("b/x"), O_WRONLY | O_CREAT, 0644) == -1 && errno == EROFS);
    check("ro mkdir", mkdir(at("b/d"), 0755) == -1 && errno == EROFS);
    check("ro unlink", unlink(at("b/new2")) == -1 && errno == EROFS);
    check("ro chmod", chmod(at("b/file"), 0600) == -1 && errno == EROFS);
    check("ro read", has(at("b/file"), "A"));
    check("rw through a", put(at("a/file"), "B") == 0 && has(at("b/file"), "B"));
    struct statvfs sv;
    check("statvfs ro", statvfs(at("b"), &sv) == 0 && (sv.f_flag & ST_RDONLY));
    check("statvfs rw", statvfs(at("a"), &sv) == 0 && !(sv.f_flag & ST_RDONLY));
    check("ro again rw", mount(0, at("b"), 0, MS_REMOUNT | MS_BIND, 0) == 0 && put(at("b/file"), "C") == 0);

    /* in use */
    int fd = open(at("b/file"), O_RDONLY);
    check("busy", umount(at("b")) == -1 && errno == EBUSY);
    check("detach", umount2(at("b"), MNT_DETACH) == 0);
    char c = 0;
    check("still open", fd >= 0 && read(fd, &c, 1) == 1 && c == 'C');
    close(fd);
    check("gone from there", access(at("b/file"), F_OK) == -1 && errno == ENOENT);

    /* MS_REC: the mounts below come along */
    check("tmpfs below", mount("tmpfs", at("a/sub"), "tmpfs", 0, 0) == 0 && put(at("a/sub/deep"), "D") == 0);
    check("bind alone", mount(at("a"), at("b"), 0, MS_BIND, 0) == 0 && access(at("b/sub/deep"), F_OK) == -1);
    check("bind rec", mount(at("a"), at("c"), 0, MS_BIND | MS_REC, 0) == 0 && has(at("c/sub/deep"), "D"));
    check("umount rec", umount(at("c/sub")) == 0 && umount(at("c")) == 0 && umount(at("b")) == 0);

    /* a file onto a file */
    check("file bind", mount(at("f1"), at("f2"), 0, MS_BIND, 0) == 0 && has(at("f2"), "one"));
    check("file umount", umount(at("f2")) == 0 && has(at("f2"), "two"));
    /* MS_REC brings a file bound onto a file below along (systemd's
       ProtectSystem= rebinding an /etc whose machine-id is a bind) */
    check("file below", put(at("a/g"), "two") == 0 && mount(at("f1"), at("a/g"), 0, MS_BIND, 0) == 0);
    check("file below, rec", mount(at("a"), at("c"), 0, MS_BIND | MS_REC, 0) == 0 && has(at("c/g"), "one"));
    check("file below, umount copy", umount(at("c/g")) == 0);
    check("file below, umount c", umount(at("c/sub")) == 0 && umount(at("c")) == 0);
    check("file below, umount a/g", umount(at("a/g")) == 0 && has(at("a/g"), "two"));
    /* a symlink mounted (open_tree, AT_SYMLINK_NOFOLLOW) onto a file just
       made, by descriptors (systemd's test-mountpoint-util): the file made
       by O_CREAT knows its mount */
    {
        int dfd = open(D, O_DIRECTORY | O_PATH | O_CLOEXEC);
        int mfd = -1, rfd = -1;
        check("symlink", symlinkat("/usr", dfd, "sym") == 0);
        check("open_tree symlink", (mfd = syscall(SYS_open_tree, dfd, "sym", AT_SYMLINK_NOFOLLOW | 1 | O_CLOEXEC)) >= 0);
        check("made", (rfd = openat(dfd, "reg", O_CLOEXEC | O_CREAT | O_EXCL, 0644)) >= 0);
        check("move onto it", syscall(SYS_move_mount, mfd, "", rfd, "", 4 | 0x40) == 0);
        struct stat st;
        char l[16] = "";
        check("a symlink there", fstatat(dfd, "reg", &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode) &&
                                 readlinkat(dfd, "reg", l, sizeof l) == 4 && memcmp(l, "/usr", 4) == 0);
        close(mfd);
        close(rfd);
        check("symlink umount", umount2(at("reg"), UMOUNT_NOFOLLOW) == 0 && unlinkat(dfd, "reg", 0) == 0 &&
                                unlinkat(dfd, "sym", 0) == 0);
        close(dfd);
    }

    /* MS_MOVE */
    check("move", mount(at("a/sub"), at("b"), 0, MS_MOVE, 0) == 0 && has(at("b/deep"), "D") &&
                  access(at("a/sub/deep"), F_OK) == -1);
    check("moved umount", umount(at("b")) == 0);

    /* nosuid, noexec, nodev */
    check("x", mkdir(at("x"), 0755) == 0 && mount("tmpfs", at("x"), "tmpfs", 0, "mode=755") == 0);
    check("suid copy", copy_self(at("x/prog"), 04755) == 0);
    check("suid runs", run_as_user(at("x/prog")) == 0);
    check("nosuid", mount(0, at("x"), 0, MS_REMOUNT | MS_NOSUID, "mode=755") == 0 && run_as_user(at("x/prog")) == 1);
    check("noexec", mount(0, at("x"), 0, MS_REMOUNT | MS_NOEXEC, "mode=755") == 0 &&
                    run_as_user(at("x/prog")) == 200 + EACCES);
    check("statvfs flags", statvfs(at("x"), &sv) == 0 && (sv.f_flag & ST_NOEXEC) && !(sv.f_flag & ST_NOSUID));
    check("nodev", mknod(at("x/null"), S_IFCHR | 0666, makedev(1, 3)) == 0 &&
                   mount(0, at("x"), 0, MS_REMOUNT | MS_NODEV, "mode=755") == 0 &&
                   open(at("x/null"), O_RDONLY) == -1 && errno == EACCES);
    check("dev again", mount(0, at("x"), 0, MS_REMOUNT, "mode=755") == 0 && (fd = open(at("x/null"), O_RDONLY)) >= 0);
    close(fd);
    check("x umount", umount(at("x")) == 0);

    /* propagation flags, proc twice */
    check("private", mount(0, D, 0, MS_PRIVATE, 0) == 0 && mount(0, D, 0, MS_SHARED, 0) == 0 &&
                     mount(0, D, 0, MS_SLAVE, 0) == 0 && mount(0, D, 0, MS_PRIVATE | MS_REC, 0) == 0);
    check("proc twice", mount("proc", at("c"), "proc", 0, 0) == 0 && access(at("c/self/stat"), F_OK) == 0 &&
                        umount(at("c")) == 0);

    /* a mount point with a space and a backslash: \040 and \134 in
       /proc/self/mountinfo and /proc/mounts, as Linux (systemd's
       BindPaths= of "a b" looked for it in vain) */
    {
        static char tab[65536];
        check("odd name mkdir", mkdir(at("s p\\q"), 0755) == 0);
        check("odd name mount", mount("odd src", at("s p\\q"), "tmpfs", 0, 0) == 0);
        const char *files[2] = { "/proc/self/mountinfo", "/proc/mounts" };
        for (int i = 0; i < 2; i++) {
            int fd = open(files[i], O_RDONLY);
            long n = 0, k;
            while (fd >= 0 && (k = read(fd, tab + n, sizeof tab - 1 - n)) > 0)
                n += k;
            if (fd >= 0)
                close(fd);
            tab[n] = 0;
            check(i ? "/proc/mounts: escaped" : "mountinfo: escaped",
                  strstr(tab, "/s\\040p\\134q ") != 0 && strstr(tab, "odd\\040src ") != 0);
        }
        check("odd name umount", umount(at("s p\\q")) == 0 && rmdir(at("s p\\q")) == 0);
    }

    /* access(W_OK) on a read-only mount: EROFS for a directory or file, a
       device node still writable (systemd's PrivateDevices= test: "test
       ! -w /dev/" as root) */
    check("ro: mount", mkdir(at("r"), 0755) == 0 && mount("tmpfs", at("r"), "tmpfs", 0, 0) == 0 &&
                       put(at("r/f"), "x") == 0 && mknod(at("r/null"), S_IFCHR | 0666, makedev(1, 3)) == 0 &&
                       mount(0, at("r"), 0, MS_REMOUNT | MS_RDONLY, 0) == 0);
    errno = 0;
    check("ro: a directory W_OK EROFS", access(at("r"), W_OK) == -1 && errno == EROFS);
    errno = 0;
    check("ro: a file W_OK EROFS", access(at("r/f"), W_OK) == -1 && errno == EROFS);
    check("ro: R_OK still", access(at("r/f"), R_OK) == 0);
    check("ro: a device node W_OK", access(at("r/null"), W_OK) == 0);
    check("ro: umount", umount(at("r")) == 0 && rmdir(at("r")) == 0);

    /* a tmpfs's own options in mountinfo: mode, uid, gid where not the
       defaults (systemd's TemporaryFileSystem=/var:mode=0700 test) */
    {
        char line[512] = "";
        check("sopts: mount", mkdir(at("o"), 0755) == 0 && mount("tmpfs", at("o"), "tmpfs", 0, "mode=700,uid=5") == 0);
        check("sopts: mode=700,uid=5", mountinfo(at("o"), line, sizeof line) &&
                                       strstr(line, " - tmpfs tmpfs rw,") && strstr(line, ",mode=700") && strstr(line, ",uid=5"));
        check("sopts: the last mode= counts", umount(at("o")) == 0 &&
                                              mount("tmpfs", at("o"), "tmpfs", 0, "mode=0755,size=1m,mode=0700") == 0 &&
                                              mountinfo(at("o"), line, sizeof line) && strstr(line, ",mode=700"));
        check("sopts: default", umount(at("o")) == 0 && mount("tmpfs", at("o"), "tmpfs", 0, 0) == 0 &&
                                mountinfo(at("o"), line, sizeof line) && !strstr(line, "mode=") && !strstr(line, "uid="));
        check("sopts: umount", umount(at("o")) == 0 && rmdir(at("o")) == 0);
    }

    /* /proc/PID/mountinfo: that process's namespace's, not the reader's
       (systemd's ProtectKernelModules= test: the service's own mount not
       in its manager's) */
    {
        int go[2], done[2];
        check("ns: pipes", pipe(go) == 0 && pipe(done) == 0 && mkdir(at("n"), 0755) == 0);
        pid_t c = fork();
        if (c == 0) {
            char b;
            int ok = unshare(CLONE_NEWNS) == 0 && mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) == 0 &&
                     mount("nsonly", at("n"), "tmpfs", 0, 0) == 0;
            write(done[1], ok ? "y" : "n", 1);
            read(go[0], &b, 1);
            _exit(0);
        }
        char b = 0, path[64];
        read(done[0], &b, 1);
        static char tab[65536];
        snprintf(path, sizeof path, "/proc/%d/mountinfo", (int)c);
        int seen[2] = { 0, 0 };
        const char *files[2] = { path, "/proc/self/mountinfo" };
        for (int i = 0; i < 2; i++) {
            int fd = open(files[i], O_RDONLY);
            long n = 0, k;
            while (fd >= 0 && (k = read(fd, tab + n, sizeof tab - 1 - n)) > 0)
                n += k;
            if (fd >= 0)
                close(fd);
            tab[n] = 0;
            seen[i] = strstr(tab, " nsonly ") != 0;
        }
        write(go[1], "x", 1);
        waitpid(c, 0, 0);
        check("ns: the child mounted", b == 'y');
        check("ns: in the child's mountinfo", seen[0]);
        check("ns: not in the reader's", !seen[1]);
        rmdir(at("n"));
        close(go[0]), close(go[1]), close(done[0]), close(done[1]);
    }

    /* a bind of /dev (a chroot's, ticket 0125): files opened through the
       original /dev (this one's console, a /dev/null) keep their names and
       do not keep the bind busy */
    {
        char bd[64], l[128], p[64];
        snprintf(bd, sizeof bd, "%s/bdev", D);
        int nul = open("/dev/null", O_RDONLY);
        check("bind /dev: mkdir", mkdir(bd, 0755) == 0);
        check("bind /dev", mount("/dev", bd, 0, MS_BIND, 0) == 0);
        for (int fd = 0; fd <= nul && nul >= 0; fd++) {
            snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
            long r = readlink(p, l, sizeof l - 1);
            if (r > 0) {
                l[r] = 0;
                if (strncmp(l, bd, strlen(bd)) == 0) {
                    printf("mnttest: FAIL bind /dev: fd %d named by the bind: %s\n", fd, l);
                    bad = 1;
                }
            }
        }
        check("bind /dev: unmounts with devices open through /dev", umount(bd) == 0);
        rmdir(bd);
        if (nul >= 0)
            close(nul);
    }

    check("tmpfs umount", chdir("/") == 0 && umount(D) == 0 && rmdir(D) == 0);
    if (!bad)
        printf("mnttest: ok\n");
    return bad;
}

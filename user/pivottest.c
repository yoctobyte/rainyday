/* Rainyday: pivot_root. In a child chrooted into a tmpfs mount: a second
   tmpfs, mounted under it, becomes the root; the first appears at put_old
   and can be unmounted. The refusals: either on the root's own mount
   (EBUSY), new_root not a mount, put_old outside it. On Linux it runs in
   its own mount namespace. Run as root. Prints "pivottest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("pivottest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static int pivot(const char *n, const char *o)
{
    return (int)syscall(SYS_pivot_root, n, o);
}

static void touch(const char *p)
{
    int fd = open(p, O_CREAT | O_WRONLY, 0644);
    close(fd);
}

int main(void)
{
    char r1[64];
    snprintf(r1, sizeof r1, "/tmp/pivot.%d", getpid());
    pid_t pid = fork();
    if (pid == 0) {
        /* Linux: a mount namespace of our own, nothing shared out */
        if (unshare(CLONE_NEWNS) == 0)
            mount(0, "/", 0, MS_REC | MS_PRIVATE, 0);
        mkdir(r1, 0755);
        check("mount r1", mount("tmpfs", r1, "tmpfs", 0, 0) == 0);
        char p[128];
        snprintf(p, sizeof p, "%s/n", r1);
        mkdir(p, 0755);
        snprintf(p, sizeof p, "%s/plain", r1);
        mkdir(p, 0755);
        snprintf(p, sizeof p, "%s/marker_r1", r1);
        touch(p);
        snprintf(p, sizeof p, "%s/n", r1);
        check("mount n", mount("tmpfs", p, "tmpfs", 0, 0) == 0);
        snprintf(p, sizeof p, "%s/n/old", r1);
        mkdir(p, 0755);
        snprintf(p, sizeof p, "%s/n/marker_n", r1);
        touch(p);
        check("chroot", chroot(r1) == 0 && chdir("/") == 0);

        /* anything on the root's own mount: EBUSY; then EINVAL */
        check("put_old on root", pivot("/n", "/plain") == -1 && errno == EBUSY);
        check("new on root", pivot("/plain", "/n/old") == -1 && errno == EBUSY);
        check("same mount", pivot("/", "/plain") == -1 && errno == EBUSY);
        mkdir("/n/sub", 0755);
        mkdir("/n/sub/x", 0755);
        check("not a mount", pivot("/n/sub", "/n/sub/x") == -1 && errno == EINVAL);
        check("put_old outside", pivot("/n/old", "/n/sub") == -1 && errno == EINVAL);
        check("pivot", pivot("/n", "/n/old") == 0);
        check("new root", access("/marker_n", F_OK) == 0);
        check("old root kept", access("/old/marker_r1", F_OK) == 0);
        char cwd[64] = "";
        check("cwd", getcwd(cwd, sizeof cwd) && strcmp(cwd, "/") == 0);
        check("umount old", umount2("/old", MNT_DETACH) == 0 && access("/old/marker_r1", F_OK) == -1);
        _exit(bad);
    }
    int st;
    check("child", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    /* systemd's sandbox: the root bound (with what is on it) on a directory,
       pivot_root(".", ".") there, the old root (now on top) taken off */
    char r2[64];
    snprintf(r2, sizeof r2, "/tmp/pivot2.%d", getpid());
    mkdir(r2, 0755);
    pid = fork();
    if (pid == 0) {
        if (unshare(CLONE_NEWNS) == 0)
            mount(0, "/", 0, MS_REC | MS_PRIVATE, 0);
        check("mount r2", mount("tmpfs", r2, "tmpfs", 0, 0) == 0);
        char q[128];
        snprintf(q, sizeof q, "%s/marker", r2);
        touch(q);
        snprintf(q, sizeof q, "%s/sub", r2);
        mkdir(q, 0755);
        check("mount sub", mount("tmpfs", q, "tmpfs", 0, 0) == 0);
        snprintf(q, sizeof q, "%s/sub/marker_sub", r2);
        touch(q);
        snprintf(q, sizeof q, "%s/b", r2);
        mkdir(q, 0755);
        check("chroot r2", chroot(r2) == 0 && chdir("/") == 0);
        check("bind root", mount("/", "/b", 0, MS_BIND | MS_REC, 0) == 0);
        check("chdir", chdir("/b") == 0);
        check("pivot . .", pivot(".", ".") == 0);
        check("umount .", umount2(".", MNT_DETACH) == 0);
        check("chdir /", chdir("/") == 0);
        check("root kept", access("/marker", F_OK) == 0);
        check("submounts kept", access("/sub/marker_sub", F_OK) == 0);
        _exit(bad);
    }
    check("child 2", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    umount2(r2, MNT_DETACH);
    rmdir(r2);
    /* (on Rainyday, with no namespaces, the new root shows where r1 was) */
    umount2(r1, MNT_DETACH);
    rmdir(r1);

    /* /proc/<pid>/root: "/" for us, a directory (pipewire and the portals
       look for its .flatpak-info), and a chrooted child's root as we name it */
    char l[128];
    ssize_t k = readlink("/proc/self/root", l, sizeof l - 1);
    check("/proc/self/root", k == 1 && l[0] == '/');
    int rf = open("/proc/self/root", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    check("/proc/self/root a directory", rf >= 0);
    errno = 0;
    check("no .flatpak-info", openat(rf, ".flatpak-info", O_RDONLY) < 0 && errno == ENOENT);
    close(rf);
    int pp[2];
    check("pipe", pipe(pp) == 0);
    mkdir("/tmp/pivot-root", 0755);
    pid = fork();
    if (pid == 0) {
        close(pp[1]);
        char c;
        if (chroot("/tmp/pivot-root") < 0)
            _exit(1);
        if (read(pp[0], &c, 1) < 0)    /* (until the parent has looked) */
            _exit(2);
        _exit(0);
    }
    close(pp[0]);
    usleep(200000);
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/root", (int)pid);
    k = readlink(path, l, sizeof l - 1);
    if (k >= 0)
        l[k] = 0;
    check("a chrooted child's root", k > 0 && strcmp(l, "/tmp/pivot-root") == 0);
    close(pp[1]);
    check("chroot child", waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    rmdir("/tmp/pivot-root");
    if (!bad)
        printf("pivottest: ok\n");
    return bad;
}

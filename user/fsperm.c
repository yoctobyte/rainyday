/* Rainyday: filesystem and /proc permission gaps (ticket 0029). Each case
   runs in a child, as uid 1000 where it is about what a user may do (when
   started as root; otherwise as whoever runs it, and the cases that need
   root to set up say "skipped"):
     cwdlink    readlink /proc/self/cwd of a cwd longer than 255 bytes, and
                longer than PATH_MAX: the path, or ENAMETOOLONG, never junk
                (the audit's H12: an unterminated buffer, kernel stack out)
     loops      40 links in a row are followed, 41 are ELOOP; links 7 deep
                and 40 wide (40^7 steps if each level is counted alone: the
                old kernel's limit of 8 nested let that through) are ELOOP
                at once
     proc       no chmod of /proc/self or its files, no new names in it, no
                names taken away (root neither); fd links stay what they
                were (O_PATH descriptors to 20 of them)
     setgid     a file made set-gid in a set-gid directory of a group its
                maker is not in loses S_ISGID; a member's keeps it
     hardlink   protected_hardlinks: no link to another's file one cannot
                read and write
     symlink    protected_symlinks: in a sticky world-writable directory a
                link owned by neither the follower nor the directory's
                owner is not followed (EACCES, root too)
     sticky     protected_regular, protected_fifos: O_CREAT (no O_EXCL) of
                a name in a sticky world-writable directory that is a file
                or FIFO of neither the caller nor the directory's owner is
                EACCES (root too); without O_CREAT it opens
     access     access() in a set-uid-root program checks the real user,
                without root's capabilities; AT_EACCESS the effective one
     utimens    utimensat with AT_SYMLINK_NOFOLLOW changes the link
     chdir      chdir and fchdir need search permission
   Prints "fsperm: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char base[64];                   /* a sticky, world-writable directory of root's */
static int root;

#define FAIL(...) do { printf("fsperm: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); return 1; } while (0)

static void become_user(gid_t extra)
{
    if (!root)
        return;
    if (setgroups(extra ? 1 : 0, &extra) || setgid(1000) || setuid(1000))
        _exit(90);
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int cwdlink(void)
{
    become_user(0);
    static char want[8192], got[8192];
    char name[101];
    memset(name, 'n', 100);
    name[100] = 0;
    if (chdir(base) || mkdir("long", 0755) || chdir("long") || !getcwd(want, sizeof want))
        FAIL("cwdlink: setup");
    int depth = 0;
    while (strlen(want) < 5000) {
        if (mkdir(name, 0755) || chdir(name))
            FAIL("cwdlink: mkdir at %d", depth);
        depth++;
        strcat(want, "/");
        strcat(want, name);
        memset(got, 'J', sizeof got);
        ssize_t n = readlink("/proc/self/cwd", got, sizeof got);
        if (n < 0 && errno == ENAMETOOLONG && strlen(want) >= PATH_MAX)
            continue;
        if (n < 0)
            FAIL("cwdlink: readlink at %zu bytes", strlen(want));
        if ((size_t)n != strlen(want) || memcmp(got, want, (size_t)n) != 0)
            FAIL("cwdlink: %zd bytes of junk for a path of %zu", n, strlen(want));
    }
    for (; depth > 0; depth--)
        if (chdir("..") || rmdir(name))
            FAIL("cwdlink: cleanup");
    return 0;
}

static int loops(void)
{
    become_user(0);
    char path[64], target[512];
    if (chdir(base) || mkdir("loops", 0755) || chdir("loops") || mkdir("c0", 0755))
        FAIL("loops: setup");
    for (int i = 1; i <= 41; i++) {
        snprintf(path, sizeof path, "c%d", i);
        snprintf(target, sizeof target, "c%d", i - 1);
        if (symlink(target, path))
            FAIL("loops: symlink");
    }
    struct stat st;
    if (stat("c40", &st) || !S_ISDIR(st.st_mode))
        FAIL("loops: 40 links in a row not followed");
    if (stat("c41", &st) == 0 || errno != ELOOP)
        FAIL("loops: 41 links in a row followed");
    /* nested: n1 -> c0/., n2 -> n1/. ... 8 deep (each leaves "/." to come back to) */
    if (symlink("c0/.", "n1"))
        FAIL("loops: symlink");
    for (int i = 2; i <= 8; i++) {
        snprintf(path, sizeof path, "n%d", i);
        snprintf(target, sizeof target, "n%d/.", i - 1);
        if (symlink(target, path))
            FAIL("loops: symlink");
    }
    if (stat("n8", &st) || !S_ISDIR(st.st_mode))
        FAIL("loops: links nested 8 deep not followed");
    /* w0 -> ".", w(i) -> "w(i-1)/w(i-1)/..." 40 times */
    if (symlink(".", "w0"))
        FAIL("loops: symlink");
    for (int i = 1; i <= 7; i++) {
        target[0] = 0;
        for (int k = 0; k < 40; k++)
            snprintf(target + strlen(target), sizeof target - strlen(target), "%sw%d", k ? "/" : "", i - 1);
        snprintf(path, sizeof path, "w%d", i);
        if (symlink(target, path))
            FAIL("loops: symlink");
    }
    double t = now();
    int r = stat("w7", &st);
    t = now() - t;
    if (r == 0 || errno != ELOOP)
        FAIL("loops: 40 wide and 7 deep not ELOOP (%d)", r);
    if (t > 0.5)
        FAIL("loops: ELOOP took %.2f s", t);
    return 0;
}

/* an O_PATH descriptor for each of 20 fd links: each still reads as its own */
static int fdlinks(void)
{
    int fds[20], links[20];
    char path[96], got[256], want[96];
    for (int i = 0; i < 20; i++) {
        snprintf(path, sizeof path, "%s/fdl%d", base, i);
        if ((fds[i] = open(path, O_CREAT | O_RDWR, 0600)) < 0)
            FAIL("proc: open %s", path);
        snprintf(path, sizeof path, "/proc/self/fd/%d", fds[i]);
        if ((links[i] = open(path, O_PATH | O_NOFOLLOW)) < 0)
            FAIL("proc: O_PATH %s", path);
    }
    for (int i = 0; i < 20; i++) {
        ssize_t n = readlinkat(links[i], "", got, sizeof got - 1);
        if (n < 0)
            FAIL("proc: readlinkat of fd link %d", i);
        got[n] = 0;
        snprintf(want, sizeof want, "%s/fdl%d", base, i);
        if (strcmp(got, want) != 0)
            FAIL("proc: fd link %d reads %s", i, got);
        close(links[i]);
        close(fds[i]);
        snprintf(path, sizeof path, "%s/fdl%d", base, i);
        unlink(path);
    }
    return 0;
}

static int proc_user(void)
{
    become_user(0);
    struct stat st;
    if (chmod("/proc/self", 0777) == 0 || (errno != EPERM && errno != EACCES))
        FAIL("proc: chmod /proc/self");
    if (stat("/proc/self/", &st) || (st.st_mode & 0222))
        FAIL("proc: /proc/self writable after all (%o)", st.st_mode);
    if (open("/proc/self/plant", O_CREAT | O_WRONLY, 0644) >= 0 || mkdir("/proc/self/plant", 0755) == 0)
        FAIL("proc: planted a file in /proc/self");
    if (unlink("/proc/self/stat") == 0)
        FAIL("proc: unlinked /proc/self/stat");
    return fdlinks();
}

static int proc_root(void)
{
    if (!root)
        return 0;
    if (chmod("/proc/self", 0777) == 0 || errno != EPERM)
        FAIL("proc: root chmod /proc/self");
    if (chmod("/proc/self/stat", 0666) == 0 || errno != EPERM)
        FAIL("proc: root chmod /proc/self/stat");
    if (open("/proc/self/plant", O_CREAT | O_WRONLY, 0644) >= 0 || mkdir("/proc/self/plant", 0755) == 0)
        FAIL("proc: root planted a file in /proc/self");
    if (unlink("/proc/self/stat") == 0 || rename("/proc/self/stat", "/proc/self/stot") == 0)
        FAIL("proc: root took /proc/self/stat away");
    return 0;
}

/* sg: set-gid, group 5000, world-writable */
static int setgid_case(gid_t extra)
{
    become_user(extra);
    char path[96];
    struct stat st;
    snprintf(path, sizeof path, "%s/sg/f%d", base, (int)extra);
    umask(0);
    int fd = open(path, O_CREAT | O_WRONLY, 02755);
    if (fd < 0 || fstat(fd, &st))
        FAIL("setgid: create");
    close(fd);
    if (st.st_gid != 5000)
        FAIL("setgid: group %d", (int)st.st_gid);
    if (!extra && (st.st_mode & S_ISGID))
        FAIL("setgid: a non-member's file kept S_ISGID (%o)", st.st_mode);
    if (extra && !(st.st_mode & S_ISGID))
        FAIL("setgid: a member's file lost S_ISGID (%o)", st.st_mode);
    return 0;
}
static int setgid_nonmember(void) { return setgid_case(0); }
static int setgid_member(void) { return setgid_case(5000); }

static int hardlink(void)
{
    become_user(0);
    char from[96], to[96];
    snprintf(from, sizeof from, "%s/rootfile", base);
    snprintf(to, sizeof to, "%s/hl", base);
    if (link(from, to) == 0 || errno != EPERM)
        FAIL("hardlink: linked root's 0600 file");
    snprintf(from, sizeof from, "%s/mine", base);
    snprintf(to, sizeof to, "%s/hl2", base);
    int fd = open(from, O_CREAT | O_WRONLY, 0600);
    close(fd);
    if (fd < 0 || link(from, to))
        FAIL("hardlink: own file");
    unlink(to);
    unlink(from);
    return 0;
}

/* rlink: 2000's, olink: root's (the directory's owner's), both to rootread (0644) */
static int symlink_case(void)
{
    char path[96];
    snprintf(path, sizeof path, "%s/rlink", base);
    if (open(path, O_RDONLY) >= 0 || errno != EACCES)
        FAIL("symlink: followed another's link in a sticky directory (uid %d)", (int)getuid());
    snprintf(path, sizeof path, "%s/olink", base);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        FAIL("symlink: the directory owner's link");
    close(fd);
    return 0;
}
static int symlink_user(void) { become_user(0); return symlink_case(); }

/* planted, pfifo: 2000's, 0666, in base (root's, 01777) */
static int sticky_case(void)
{
    char path[96];
    snprintf(path, sizeof path, "%s/planted", base);
    if (open(path, O_CREAT | O_WRONLY, 0600) >= 0 || errno != EACCES)
        FAIL("sticky: O_CREAT opened another's file in a sticky directory (uid %d)", (int)getuid());
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        FAIL("sticky: without O_CREAT: %s", strerror(errno));
    close(fd);
    snprintf(path, sizeof path, "%s/pfifo", base);
    if (open(path, O_CREAT | O_RDONLY | O_NONBLOCK, 0600) >= 0 || errno != EACCES)
        FAIL("sticky: O_CREAT opened another's FIFO in a sticky directory (uid %d)", (int)getuid());
    snprintf(path, sizeof path, "%s/rootfile", base);   /* the directory owner's: as before */
    if (getuid() == 0 && (fd = open(path, O_CREAT | O_WRONLY, 0600)) < 0)
        FAIL("sticky: the directory owner's file: %s", strerror(errno));
    if (getuid() == 0)
        close(fd);
    return 0;
}
static int sticky_user(void) { become_user(0); return sticky_case(); }

static int access_case(void)
{
    char path[96];
    snprintf(path, sizeof path, "%s/rootfile", base);
    if (setresuid(1000, 0, 0))
        FAIL("access: setresuid");
    if (access(path, R_OK) == 0 || errno != EACCES)
        FAIL("access: the real user (1000) may read root's 0600 file");
    if (faccessat(AT_FDCWD, path, R_OK, AT_EACCESS))
        FAIL("access: AT_EACCESS (euid 0) may not");
    return 0;
}

static int utimens(void)
{
    become_user(0);
    char f[96], l[96];
    snprintf(f, sizeof f, "%s/ufile", base);
    snprintf(l, sizeof l, "%s/ulink", base);
    int fd = open(f, O_CREAT | O_WRONLY, 0644);
    close(fd);
    if (fd < 0 || symlink("ufile", l))
        FAIL("utimens: setup");
    struct timespec ts[2] = { { 1000000, 0 }, { 1000000, 0 } };
    if (utimensat(AT_FDCWD, l, ts, AT_SYMLINK_NOFOLLOW))
        FAIL("utimens: utimensat");
    struct stat sf, sl;
    if (stat(f, &sf) || lstat(l, &sl))
        FAIL("utimens: stat");
    if (sl.st_mtime != 1000000 || sf.st_mtime == 1000000)
        FAIL("utimens: the target changed, not the link (%ld %ld)", (long)sl.st_mtime, (long)sf.st_mtime);
    unlink(l);
    unlink(f);
    return 0;
}

static int chdir_case(void)
{
    become_user(0);
    char d[96];
    snprintf(d, sizeof d, "%s/nox", base);
    if (mkdir(d, 0755) || chmod(d, 0644))
        FAIL("chdir: setup");
    if (chdir(d) == 0 || errno != EACCES)
        FAIL("chdir: into a directory without search permission");
    int fd = open(d, O_RDONLY | O_DIRECTORY);
    if (fd < 0)
        FAIL("chdir: open");
    if (fchdir(fd) == 0 || errno != EACCES)
        FAIL("chdir: fchdir into a directory without search permission");
    close(fd);
    rmdir(d);
    return 0;
}

static int run(const char *name, int (*fn)(void), int need_root)
{
    if (need_root && !root) {
        printf("fsperm: %s skipped (not root)\n", name);
        return 0;
    }
    fflush(stdout);
    pid_t c = fork();
    if (c < 0)
        FAIL("fork");
    if (c == 0)
        _exit(fn());
    int st;
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st)) {
        printf("fsperm: FAIL %s (status 0x%x)\n", name, st);
        return 1;
    }
    return 0;
}

int main(void)
{
    root = getuid() == 0;
    snprintf(base, sizeof base, "/tmp/fsperm.XXXXXX");
    if (!mkdtemp(base) || chmod(base, 01777))
        FAIL("mkdtemp");
    if (root) {
        char path[96];
        snprintf(path, sizeof path, "%s/rootfile", base);
        int fd = open(path, O_CREAT | O_WRONLY, 0600);
        close(fd);
        snprintf(path, sizeof path, "%s/sg", base);
        if (fd < 0 || mkdir(path, 0777) || chown(path, 0, 5000) || chmod(path, 02777))
            FAIL("setup");
        snprintf(path, sizeof path, "%s/rootread", base);
        fd = open(path, O_CREAT | O_WRONLY, 0644);
        close(fd);
        snprintf(path, sizeof path, "%s/rlink", base);
        if (fd < 0 || symlink("rootread", path) || lchown(path, 2000, 2000))
            FAIL("setup");
        snprintf(path, sizeof path, "%s/olink", base);
        if (symlink("rootread", path))
            FAIL("setup");
        snprintf(path, sizeof path, "%s/planted", base);
        fd = open(path, O_CREAT | O_WRONLY, 0666);
        close(fd);
        if (fd < 0 || chown(path, 2000, 2000) || chmod(path, 0666))
            FAIL("setup");
        snprintf(path, sizeof path, "%s/pfifo", base);
        if (mkfifo(path, 0666) || chown(path, 2000, 2000) || chmod(path, 0666))
            FAIL("setup");
    }
    int bad = 0;
    bad |= run("cwdlink", cwdlink, 0);
    bad |= run("loops", loops, 0);
    bad |= run("proc", proc_user, 0);
    bad |= run("proc (root)", proc_root, 1);
    bad |= run("setgid", setgid_nonmember, 1);
    bad |= run("setgid (member)", setgid_member, 1);
    bad |= run("hardlink", hardlink, 1);
    bad |= run("symlink", symlink_user, 1);
    bad |= run("symlink (root)", symlink_case, 1);
    bad |= run("sticky", sticky_user, 1);
    bad |= run("sticky (root)", sticky_case, 1);
    bad |= run("access", access_case, 1);
    bad |= run("utimens", utimens, 0);
    bad |= run("chdir", chdir_case, 0);
    char cmd[96];
    snprintf(cmd, sizeof cmd, "rm -rf %s", base);
    if (system(cmd) != 0)
        rmdir(base);
    if (!bad)
        printf("fsperm: ok\n");
    return bad;
}

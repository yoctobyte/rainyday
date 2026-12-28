/* What is removed or unmounted goes, its memory with it, once nothing uses
   it: and not before. Directories removed with an open file, a process or
   a mount in them; mounts taken off lazily; a tmpfs's contents after its
   last umount (they had stayed for good); namespaces left with mounts in
   them. Runs on Linux too (as root). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static char base[64];

#define CHECK(c, ...) do { if (!(c)) { printf("goneplacetest: FAIL " __VA_ARGS__); \
                                       printf(" (line %d, errno %d)\n", __LINE__, errno); bad = 1; } } while (0)

static long meminfo(const char *key)
{
    char line[128];
    long v = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, key, strlen(key)) == 0)
            v = atol(line + strlen(key) + 1);
    if (f)
        fclose(f);
    return v;
}

static int put(const char *path, long kib)
{
    static char b[1024];
    memset(b, 'x', sizeof b);
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    for (long i = 0; fd >= 0 && i < kib; i++)
        if (write(fd, b, sizeof b) != sizeof b) {
            close(fd);
            return -1;
        }
    return fd;
}

/* removed with a file open in it, a link to another left, a process in it */
static void directories(void)
{
    char at[256], link[256];
    struct stat st;
    CHECK(mkdir("d", 0755) == 0 && mkdir("d/e", 0755) == 0, "mkdir");
    int fd = put("d/e/f", 1), dir = open("d/e", O_RDONLY | O_DIRECTORY);
    CHECK(fd >= 0 && dir >= 0, "open");
    int h = put("h", 1);
    close(h);
    CHECK(rename("h", "d/e/h") == 0 && linkat(AT_FDCWD, "d/e/h", AT_FDCWD, "kept", 0) == 0, "link");
    CHECK(unlink("d/e/f") == 0 && unlink("d/e/h") == 0 && rmdir("d/e") == 0 && rmdir("d") == 0, "removing them");
    for (int i = 0; i < 50; i++) {      /* (whatever was freed too early is something else by now) */
        char n[32];
        snprintf(n, sizeof n, "n%d", i);
        CHECK(mkdir(n, 0700) == 0 && rmdir(n) == 0, "mkdir, rmdir");
    }
    CHECK(fstat(fd, &st) == 0 && st.st_size == 1024 && st.st_nlink == 0, "the open file");
    CHECK(fstat(dir, &st) == 0 && S_ISDIR(st.st_mode) && st.st_nlink == 0, "the open directory");
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, at, sizeof at - 1);
    CHECK(n > 0 && (at[n] = 0, strstr(at, "f (deleted)")), "its name: %s", n > 0 ? at : "none");
    CHECK(openat(dir, "x", O_CREAT | O_RDWR, 0600) < 0 && errno == ENOENT, "a file made in the removed directory");
    int up = openat(dir, "..", O_RDONLY | O_DIRECTORY);
    CHECK(up >= 0 || errno == ENOENT, "its ..");
    if (up >= 0)
        close(up);
    close(fd);
    close(dir);
    CHECK(stat("kept", &st) == 0 && st.st_nlink == 1 && unlink("kept") == 0, "the other link");

    CHECK(mkdir("w", 0755) == 0 && mkdir("w/v", 0755) == 0, "mkdir w/v");
    int ready[2], go[2];
    CHECK(pipe(ready) == 0 && pipe(go) == 0, "pipe");
    pid_t pid = fork();
    if (pid == 0) {
        char c;
        close(ready[0]);
        close(go[1]);
        if (chdir("w/v") < 0 || write(ready[1], "r", 1) != 1 || read(go[0], &c, 1) != 0)
            _exit(1);
        if (open("x", O_CREAT | O_RDWR, 0600) >= 0 || errno != ENOENT)
            _exit(2);
        if (stat(".", &st) < 0 || st.st_nlink != 0)
            _exit(3);
        if (getcwd(at, sizeof at) || errno != ENOENT)
            _exit(4);
        n = readlink("/proc/self/cwd", at, sizeof at - 1);
        if (n < 0 || (at[n] = 0, !strstr(at, "/w/v (deleted)") || at[n - 1] != ')'))
            _exit(7);
        if (chdir("..") < 0 && errno != ENOENT)
            _exit(5);
        _exit(chdir("/") < 0 ? 6 : 0);
    }
    char c;
    close(ready[1]);
    close(go[0]);
    CHECK(read(ready[0], &c, 1) == 1 && rmdir("w/v") == 0 && rmdir("w") == 0, "removing where a process is");
    for (int i = 0; i < 50; i++)
        CHECK(mkdir("z", 0700) == 0 && rmdir("z") == 0, "mkdir, rmdir");
    close(go[1]);
    close(ready[0]);
    int s = 0;
    waitpid(pid, &s, 0);
    CHECK(s == 0, "the process in it: %#x", s);
}

/* the same on ext2, where a loop device and mke2fs are */
static void on_ext2(void)
{
    if (system("dd if=/dev/zero of=img bs=1M count=8 2>/dev/null && mke2fs -F img >/dev/null 2>&1 && mkdir -p m && "
               "mount -o loop -t ext2 img m 2>/dev/null") != 0)
        return;
    CHECK(chdir("m") == 0, "chdir");
    directories();
    CHECK(chdir("..") == 0 && umount("m") == 0 && rmdir("m") == 0 && unlink("img") == 0, "umount the disk");
    printf("goneplacetest: (on ext2 too)\n");
}

/* a bind of a directory removed at its own place, and mounts taken off in use */
static void mounts(void)
{
    struct stat st;
    CHECK(mkdir("s", 0755) == 0 && mkdir("t", 0755) == 0 && mkdir("s/in", 0755) == 0, "mkdir");
    int fd = put("s/in/f", 1);
    close(fd);
    CHECK(mount("s/in", "t", 0, MS_BIND, 0) == 0, "bind");
    CHECK(unlink("s/in/f") == 0 && rmdir("s/in") == 0 && rmdir("s") == 0, "the bound directory removed");
    CHECK(stat("t", &st) == 0 && st.st_nlink == 0, "seen where it is bound");
    CHECK(open("t/x", O_CREAT | O_RDWR, 0600) < 0 && errno == ENOENT, "a file made there");
    CHECK(umount("t") == 0, "umount");

    CHECK(mount("none", "t", "tmpfs", 0, 0) == 0 && mkdir("t/a", 0755) == 0 && mkdir("t/a/b", 0755) == 0, "tmpfs");
    fd = put("t/a/f", 64);
    char *m = mmap(0, 65536, PROT_READ, MAP_SHARED, fd, 0);
    int dir = open("t/a", O_RDONLY | O_DIRECTORY);
    CHECK(fd >= 0 && dir >= 0 && m != MAP_FAILED, "a file in it");
    CHECK(umount("t") < 0 && errno == EBUSY, "umount while in use");
    CHECK(umount2("t", MNT_DETACH) == 0, "umount -l");
    CHECK(stat("t/a", &st) < 0 && errno == ENOENT, "still there");
    CHECK(openat(dir, "g", O_CREAT | O_RDWR, 0600) >= 0, "a file made in it, by descriptor");
    CHECK(fstatat(dir, "f", &st, 0) == 0 && st.st_size == 65536, "the file by descriptor");
    CHECK(fstatat(dir, "b/../../a/b", &st, 0) == 0, "a walk up and down in it");
    CHECK(dup2(dir, 100) == 100 && close(dir) == 0 && close(100) == 0, "close");
    CHECK(close(fd) == 0, "close");
    CHECK(m[65535] == 'x', "the mapping");
    munmap(m, 65536);
    /* the g above is still open: held to the end of this process */
    CHECK(rmdir("t") == 0, "rmdir");
}

/* nothing stays of a round of these */
static void round_of(int kib)
{
    int fd;
    CHECK(mkdir("t", 0755) == 0 && mount("none", "t", "tmpfs", 0, 0) == 0, "tmpfs");
    CHECK(mkdir("t/a", 0755) == 0 && mkdir("t/a/b", 0755) == 0 && mkdir("t/c", 0755) == 0, "mkdir in it");
    CHECK((fd = put("t/a/b/f", kib)) >= 0, "writing");
    close(fd);
    CHECK(link("t/a/b/f", "t/c/f") == 0 && symlink("a/b/f", "t/l") == 0 && mkfifo("t/p", 0600) == 0, "links");
    CHECK(umount("t") == 0 && rmdir("t") == 0, "umount");
}

static void in_a_namespace(int kib)
{
    int s = 0;
    pid_t pid = fork();
    if (pid == 0) {
        if (unshare(CLONE_NEWNS) < 0 || mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) < 0)
            _exit(1);
        bad = 0;
        CHECK(mkdir("t", 0755) == 0 && mount("none", "t", "tmpfs", 0, 0) == 0 && chdir("t") == 0, "tmpfs");
        CHECK(put("f", kib) >= 0, "writing");
        _exit(bad);                     /* (with it mounted, in it, the file open) */
    }
    waitpid(pid, &s, 0);
    CHECK(s == 0, "in a namespace: %#x", s);
    CHECK(rmdir("t") == 0, "rmdir");
}

/* rounds leave no memory taken: not their pages, nor small blocks */
static void kept(const char *what, void (*f)(int), int kib)
{
    for (int i = 0; i < 3; i++)
        f(64);
    long free0 = meminfo("MemFree"), small0 = meminfo("KmallocSmall");
    for (int i = 0; i < 12; i++)
        f(kib);
    long lost = free0 - meminfo("MemFree"), small = meminfo("KmallocSmall") - small0;
    for (int i = 0; i < 20 && lost > 6 * kib + 2048; i++) {    /* (Linux frees a namespace later) */
        usleep(100000);
        lost = free0 - meminfo("MemFree");
    }
    CHECK(lost <= 6 * kib + 2048, "%s: 12 rounds of %d KiB left %ld KiB less free", what, kib, lost);
    CHECK(small < 12, "%s: 12 rounds left %ld blocks", what, small);
    if (small0)
        printf("goneplacetest: (%s: %ld KiB, %ld blocks)\n", what, lost, small);
}

static void dirs_round(int kib)
{
    (void)kib;
    for (int i = 0; i < 20; i++)
        CHECK(mkdir("q", 0755) == 0 && mkdir("q/r", 0755) == 0 && rmdir("q/r") == 0 && rmdir("q") == 0, "mkdir");
}

static void run(void (*f)(void))
{
    int s = 0;
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        bad = 0;
        f();
        fflush(stdout);
        _exit(bad);
    }
    waitpid(pid, &s, 0);
    if (s)
        bad = 1;
}

int main(void)
{
    if (geteuid() != 0) {
        printf("goneplacetest: skipped (not root)\n");
        return 0;
    }
    setvbuf(stdout, 0, _IOLBF, 0);
    snprintf(base, sizeof base, "/tmp/gone%d", (int)getpid());
    if (unshare(CLONE_NEWNS) < 0 || mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) < 0 || mkdir(base, 0755) < 0 ||
        mount("none", base, "tmpfs", 0, 0) < 0 || chdir(base) < 0) {
        printf("goneplacetest: FAIL setting up: %s\n", strerror(errno));
        return 1;
    }
    run(directories);
    run(on_ext2);
    run(mounts);
    kept("directories", dirs_round, 0);
    kept("a tmpfs", round_of, 4096);
    kept("a namespace", in_a_namespace, 4096);
    CHECK(chdir("/") == 0 && umount(base) == 0 && rmdir(base) == 0, "the end");
    printf("goneplacetest: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

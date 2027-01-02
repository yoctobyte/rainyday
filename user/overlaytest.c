/* Rainyday: overlayfs (ticket 0198). Two lower layers and an upper one: what
   is seen, merged listings, copy-up on write, append, chmod, link and an
   attribute, holes kept, whiteouts and opaque directories (by what a new
   mount of the same layers shows), renames (a lower directory's is EXDEV),
   an unlinked open file, a mapped one, a program run from it, a tmpfile,
   layers never written, read-only without an upper, statfs, the new mount
   API, busy and unmounted, one in a namespace that ends. Layers on a tmpfs, and on ext2 where a loop device
   and mke2fs are there. Runs on Linux too (as root, or in
   "unshare -Urm" with OVL_USERX=1). Prints "overlaytest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

static int bad;
static const char *where = "tmpfs";
#define CHECK(c, what) do { if (!(c)) { int e_ = errno; \
    printf("overlaytest: FAIL %s: %s (errno %d)\n", where, what, e_); bad = 1; } } while (0)

static void put(const char *p, const char *s)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, s, strlen(s)) == (ssize_t)strlen(s), p);
    close(fd);
}

static int is(const char *p, const char *s)
{
    char b[256];
    int fd = open(p, O_RDONLY);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    return strcmp(b, s) == 0;
}

static int gone(const char *p)
{
    struct stat st;
    return lstat(p, &st) < 0 && errno == ENOENT;
}

static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* the names in a directory, sorted, a space after each */
static const char *names(const char *p)
{
    static char out[1024];
    char *v[64];
    int n = 0;
    DIR *d = opendir(p);
    out[0] = 0;
    if (!d)
        return "none";
    for (struct dirent *e; (e = readdir(d)) && n < 64;)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            v[n++] = strdup(e->d_name);
    closedir(d);
    qsort(v, n, sizeof *v, cmp);
    for (int i = 0; i < n; i++) {
        strcat(out, v[i]);
        strcat(out, " ");
        free(v[i]);
    }
    return out;
}

static const char *extra;
static int mnt(const char *opts)
{
    char o[512];
    snprintf(o, sizeof o, "%s%s", opts, extra);
    return mount("overlay", "m", "overlay", 0, o);
}
#define ALL "lowerdir=l1:l2,upperdir=u,workdir=w"

static void again(void)
{
    CHECK(umount("m") == 0, "umount");
    CHECK(mnt(ALL) == 0, "mounted again");
}

static int whiteout(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0 && S_ISCHR(st.st_mode) && st.st_rdev == makedev(0, 0);
}

static void layers(void)
{
    struct stat st, s2;
    struct statfs sf;
    char b[4096];
    umask(022);
    static const char *dirs[] = { "l1", "l2", "u", "w", "m", "l1/both", "l2/both", "l2/deep", "l2/deep/er", "l1/hide",
                                  "l2/dir", "l2/rmd" };
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; i++)
        CHECK(mkdir(dirs[i], 0755) == 0, dirs[i]);
    put("l1/a", "one"), put("l2/a", "two"), put("l2/b", "bee"), put("l1/both/x", "x1"), put("l2/both/x", "x2");
    put("l2/both/y", "y2"), put("l2/deep/er/f", "deep"), put("l2/hide", "file under a directory"), put("l2/dir/k", "k");
    put("l2/open", "still here"), put("l2/map", "mapped"), put("l2/rmd/z", "z"), put("l2/ln", "link"), put("l2/tr", "truncate");
    put("l2/mv", "moved"), put("l2/att", "att"), put("l2/over", "over");
    CHECK(symlink("b", "l2/sym") == 0, "symlink");
    int fd = open("l2/holes", O_RDWR | O_CREAT, 0600);
    CHECK(pwrite(fd, "end", 3, 8 << 20) == 3, "holes");
    close(fd);
    CHECK(chmod("l2/b", 0640) == 0, "chmod lower");
    /* user 1000 kept out by an ACL: u::rw- u:1000:--- g::r-- m::r-- o::r-- */
    static const unsigned char acl[] = { 2, 0, 0, 0, 1, 0, 6, 0, 255, 255, 255, 255, 2, 0, 0, 0, 0xe8, 3, 0, 0,
        4, 0, 4, 0, 255, 255, 255, 255, 16, 0, 4, 0, 255, 255, 255, 255, 32, 0, 4, 0, 255, 255, 255, 255 };
    int acls = !*extra && setxattr("l2/both/y", "system.posix_acl_access", acl, sizeof acl, 0) == 0;

    /* only lower ones: read-only */
    CHECK(mnt("lowerdir=l1:l2") == 0, "mount without an upper");
    CHECK(is("m/a", "one") && is("m/b", "bee"), "read without an upper");
    CHECK(open("m/n", O_WRONLY | O_CREAT, 0644) < 0 && errno == EROFS, "create read-only");
    CHECK(open("m/a", O_WRONLY) < 0 && errno == EROFS, "write read-only");
    CHECK(umount("m") == 0, "umount read-only");
    CHECK(mnt("upperdir=u,workdir=w") < 0 && errno == EINVAL, "no lowerdir");
    CHECK(mnt("lowerdir=l1,upperdir=u") < 0 && errno == EINVAL, "no workdir");
    CHECK(mnt("lowerdir=none") < 0 && errno == ENOENT, "no such layer");

    CHECK(mnt(ALL) == 0, "mount");
    CHECK(is("m/a", "one") && is("m/b", "bee") && is("m/both/x", "x1") && is("m/both/y", "y2"), "what is seen");
    CHECK(is("m/sym", "bee"), "symlink followed");
    CHECK(!strcmp(names("m/both"), "x y "), "merged listing");
    CHECK(!strcmp(names("m"), "a att b both deep dir hide holes ln map mv open over rmd sym tr "), "root listing");
    CHECK(!strcmp(names("m/hide"), ""), "a directory hides a file");
    CHECK(statfs("m", &sf) == 0 && sf.f_type == 0x794c7630 && sf.f_blocks, "statfs");
    CHECK(!strcmp(names("u"), ""), "nothing copied by reading");

    /* copy up */
    stat("m/b", &st);
    fd = open("m/b", O_WRONLY | O_APPEND);
    CHECK(fd >= 0 && write(fd, "+", 1) == 1, "append");
    close(fd);
    CHECK(is("m/b", "bee+") && is("u/b", "bee+") && is("l2/b", "bee"), "appended in the upper only");
    CHECK(stat("m/b", &s2) == 0 && (s2.st_mode & 07777) == 0640 && s2.st_ino == st.st_ino, "mode and inode kept");
    put("m/deep/er/f", "new");
    CHECK(is("m/deep/er/f", "new") && is("u/deep/er/f", "new") && is("l2/deep/er/f", "deep"), "directories copied up");
    CHECK(chmod("m/both/y", 0600) == 0 && stat("u/both/y", &st) == 0 && (st.st_mode & 07777) == 0600 &&
          is("u/both/y", "y2") && stat("l2/both/y", &st) == 0 && (st.st_mode & 07777) == 0644, "chmod copies up");
    CHECK(truncate("m/tr", 5) == 0 && is("m/tr", "trunc") && is("l2/tr", "truncate"), "truncate");
    fd = open("m/holes", O_RDWR);
    CHECK(fd >= 0 && pwrite(fd, "s", 1, 0) == 1 && pread(fd, b, 4, (8 << 20) - 1) == 4 && !memcmp(b, "\0end", 4), "holes copied");
    close(fd);
    CHECK(stat("u/holes", &st) == 0 && st.st_size == (8 << 20) + 3 && st.st_blocks < 1024, "holes stay holes");
    CHECK(link("m/ln", "m/ln2") == 0 && is("m/ln2", "link") && stat("m/ln", &st) == 0 && stat("m/ln2", &s2) == 0 &&
          st.st_nlink == 2 && st.st_ino == s2.st_ino, "link");
    if (setxattr("l2/att", "user.t", "v", 1, 0) == 0) {
        CHECK(getxattr("m/att", "user.t", b, 9) == 1 && *b == 'v', "attribute through");
        CHECK(setxattr("m/att", "user.u", "w", 1, 0) == 0 && getxattr("u/att", "user.t", b, 9) == 1 &&
              getxattr("l2/att", "user.u", b, 9) < 0, "attributes copied up");
        CHECK(listxattr("m/both", b, sizeof b) == 0, "the overlay's own attributes hidden");
    }

    if (acls) {
        CHECK(getxattr("u/both/y", "system.posix_acl_access", b, sizeof b) == sizeof acl, "an ACL copied up");
        CHECK(setxattr("m/deep/er/f", "system.posix_acl_access", acl, sizeof acl, 0) == 0, "an ACL set");
        pid_t pid = fork();
        if (pid == 0) {
            if (setgid(1000) || setuid(1000))
                _exit(1);
            _exit(open("m/ln", O_RDONLY) < 0 ? 2 : open("m/deep/er/f", O_RDONLY) >= 0 ? 3 : errno == EACCES ? 0 : 4);
        }
        int ws = 0;
        waitpid(pid, &ws, 0);
        CHECK(ws == 0, "an ACL holds");
    }

    /* removing */
    CHECK(unlink("m/a") == 0 && gone("m/a") && whiteout("u/a") && is("l1/a", "one"), "unlink: whiteout");
    CHECK(rmdir("m/dir") < 0 && errno == ENOTEMPTY, "rmdir of a full one");
    CHECK(unlink("m/dir/k") == 0 && rmdir("m/dir") == 0 && gone("m/dir") && whiteout("u/dir"), "rmdir");
    CHECK(mkdir("m/wd", 0755) == 0 && chdir("m/wd") == 0 && rmdir("../wd") == 0, "the working directory removed");
    CHECK(!strcmp(names("."), "") && open("n", O_CREAT | O_WRONLY, 0600) < 0 && errno == ENOENT &&
          listxattr(".", b, sizeof b) == 0 && stat(".", &st) == 0, "and still there, empty");
    CHECK(chdir("../..") == 0 || chdir("/tmp/ovl") == 0, "back out");
    CHECK(mkdir("m/dir", 0755) == 0 && !strcmp(names("m/dir"), ""), "made again: empty");
    CHECK(unlink("m/rmd/z") == 0 && !strcmp(names("m/rmd"), ""), "whiteout in a merged directory");
    put("m/new", "new"), put("m/dir/q", "q");
    CHECK(unlink("m/new") == 0 && gone("u/new"), "an upper file leaves no whiteout");
    fd = open("m/open", O_RDONLY);
    int fw = open("m/over", O_RDWR);
    CHECK(unlink("m/open") == 0 && read(fd, b, 99) == 10 && !memcmp(b, "still here", 10), "unlinked and open");
    CHECK(unlink("m/over") == 0 && pwrite(fw, "O", 1, 0) == 1 && pread(fw, b, 9, 0) == 4 && !memcmp(b, "Over", 4) &&
          fstat(fw, &st) == 0 && st.st_nlink == 0, "unlinked, open and written");
    close(fd), close(fw);

    /* renaming */
    CHECK(rename("m/mv", "m/dir/mv2") == 0 && gone("m/mv") && whiteout("u/mv") && is("m/dir/mv2", "moved"), "rename");
    CHECK(rename("m/deep", "m/deep2") < 0 && errno == EXDEV, "a lower directory's rename");
    CHECK(mkdir("m/d1", 0755) == 0, "mkdir d1");
    put("m/d1/in", "in");
    CHECK(rename("m/d1", "m/rmd") == 0 && !strcmp(names("m/rmd"), "in "), "rename over a lower directory");
    CHECK(rename("m/dir/mv2", "m/sym") == 0 && is("m/sym", "moved"), "rename over a lower symlink");
    put("m/a", "back");
    CHECK(is("m/a", "back") && !strcmp(names("m"), "a att b both deep dir hide holes ln ln2 map rmd sym tr "), "listing now");

    /* mapped */
    fd = open("m/map", O_RDWR);
    char *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED && !memcmp(p, "mapped", 6), "mmap");
    if (p != MAP_FAILED) {
        p[0] = 'M';
        CHECK(pread(fd, b, 6, 0) == 6 && *b == 'M', "a store is read");
        CHECK(msync(p, 4096, MS_SYNC) == 0 && is("u/map", "Mapped") && is("l2/map", "mapped"), "and is the upper's");
        munmap(p, 4096);
    }
    CHECK(fsync(fd) == 0, "fsync");
    close(fd);
    fd = open("m/dir", O_TMPFILE | O_RDWR, 0600);
    if (fd >= 0 || errno != EOPNOTSUPP)
        CHECK(fd >= 0 && write(fd, "t", 1) == 1 && !strcmp(names("m/dir"), "q "), "tmpfile");
    CHECK(umount("m") < 0 && errno == EBUSY, "busy");
    close(fd);

    /* the same after a new mount: it is all in the layers */
    again();
    CHECK(!strcmp(names("m"), "a att b both deep dir hide holes ln ln2 map rmd sym tr "), "listing, mounted again");
    CHECK(!strcmp(names("m/rmd"), "in ") && !strcmp(names("m/dir"), "q "), "opaque, mounted again");
    CHECK(is("m/a", "back") && is("m/ln2", "link") && is("m/map", "Mapped") && gone("m/mv") && gone("m/open"),
          "contents, mounted again");
    CHECK(!strcmp(names("w/work"), ""), "nothing left in the work directory");
    CHECK(is("l1/a", "one") && is("l2/b", "bee") && !strcmp(names("l2"),
          "a att b both deep dir hide holes ln map mv open over rmd sym tr "), "the lower layers as they were");

    /* many made and removed */
    int ok = 1;
    for (int i = 0; i < 300; i++) {
        snprintf(b, sizeof b, "m/dir/n%d", i);
        int f = open(b, O_CREAT | O_EXCL | O_WRONLY, 0644);
        ok &= f >= 0 && write(f, b, 5) == 5;
        close(f);
    }
    for (int i = 0; i < 300; i++) {
        snprintf(b, sizeof b, "m/dir/n%d", i);
        ok &= unlink(b) == 0;
    }
    CHECK(ok && !strcmp(names("m/dir"), "q "), "300 files");
    CHECK(umount("m") == 0, "last umount");
}

/* a program run from it, and the new mount API */
static void more(void)
{
    char cmd[256];
    int in = open("/proc/self/exe", O_RDONLY), out = open("l2/prog", O_WRONLY | O_CREAT, 0755);
    for (ssize_t n; (n = read(in, cmd, sizeof cmd)) > 0;)
        if (write(out, cmd, (size_t)n) != n)
            CHECK(0, "copy");
    close(in), close(out);
    CHECK(mnt(ALL) == 0, "mount for a program");
    pid_t pid = fork();
    if (pid == 0) {
        execl("m/prog", "prog", "child", (char *)0);
        _exit(9);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 42, "a program from it");
    CHECK(umount("m") == 0, "umount after it");

    int fs = (int)syscall(430 /* fsopen */, "overlay", 0);
    if (fs < 0)
        return;
#define SET(k, v) syscall(431, fs, 1, k, v, 0)
    char l1[300], cwd[200];
    snprintf(l1, sizeof l1, "%s/l1", getcwd(cwd, sizeof cwd));
    CHECK(SET("source", "overlay") == 0, "fsconfig source");
    if (SET("lowerdir+", l1) == 0) {
        snprintf(l1, sizeof l1, "%s/l2", cwd);
        CHECK(SET("lowerdir+", l1) == 0, "fsconfig lowerdir+");
        if (*extra)
            CHECK(syscall(431, fs, 0, "userxattr", 0, 0) == 0, "fsconfig userxattr");
        CHECK(syscall(431, fs, 6, 0, 0, 0) == 0, "fsconfig create");
        int m = (int)syscall(432, fs, 0, 0);
        CHECK(m >= 0 && syscall(429, m, "", AT_FDCWD, "m", 4) == 0 && is("m/a", "one") && is("m/b", "bee"), "fsmount");
        close(m);
        CHECK(umount("m") == 0, "umount of it");
    }
    close(fs);
}

/* a namespace of its own (a container) with an overlay in it, a file there
   written through a mapping, and the process gone with both: the write is in
   the upper layer, and the layers' filesystem is free again (main unmounts) */
static void container(void)
{
    mkdir("cu", 0755), mkdir("cw", 0755), mkdir("cm", 0755);
    pid_t c = fork();
    if (c == 0) {
        char o[100];
        snprintf(o, sizeof o, "lowerdir=l1,upperdir=cu,workdir=cw%s", extra);
        if (unshare(CLONE_NEWNS) < 0 || mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) < 0 ||
            mount("overlay", "cm", "overlay", 0, o) < 0)
            _exit(1);
        int fd = open("cm/f", O_RDWR | O_CREAT, 0644);
        if (fd < 0 || write(fd, "boxed", 5) != 5)
            _exit(2);
        char *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED)
            _exit(3);
        p[0] = 'B';
        _exit(0);
    }
    int st = -1;
    waitpid(c, &st, 0);
    CHECK(st == 0, "an overlay in a namespace of its own");
    CHECK(is("cu/f", "Boxed"), "what a mapping there wrote, the process gone");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "child"))
        return 42;
    setvbuf(stdout, 0, _IOLBF, 0);
    extra = getenv("OVL_USERX") ? ",userxattr" : "";
    mkdir("/tmp/ovl", 0755);
    if (chdir("/tmp/ovl") < 0 || mount("t", "/tmp/ovl", "tmpfs", 0, "mode=755") < 0 || chdir("/tmp/ovl") < 0) {
        printf("overlaytest: FAIL no tmpfs (errno %d)\n", errno);
        return 1;
    }
    layers();
    more();
    container();
    CHECK(chdir("/tmp") == 0 && umount("/tmp/ovl") == 0, "the layers' tmpfs unmounted");
    if (!*extra && system("d=/tmp/ovl.img; dd if=/dev/zero of=$d bs=1M count=24 2>/dev/null && "
                          "mke2fs -F $d >/dev/null 2>&1 && mount -o loop -t ext2 $d /tmp/ovl 2>/dev/null") == 0 &&
        chdir("/tmp/ovl") == 0) {
        where = "ext2";
        layers();
        more();
        container();
        printf("overlaytest: on ext2 too\n");
        CHECK(chdir("/tmp") == 0 && umount("/tmp/ovl") == 0, "the layers' disk unmounted");
    } else {
        printf("overlaytest: no ext2 on a loop device here: tmpfs only\n");
    }
    unlink("/tmp/ovl.img");             /* (24 MiB of RAM: too much for the tests after it on a small machine) */
    if (!bad)
        printf("overlaytest: ok\n");
    return bad;
}

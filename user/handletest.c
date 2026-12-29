/* Rainyday: name_to_handle_at and open_by_handle_at (systemd compares
   files and mounts by handles). On a tmpfs: a buffer too small says the
   size (EOVERFLOW); two links to a file give one handle, another file
   another; the mount id is statx's; the handle opens the file again
   (read back), a directory's opens with O_PATH; once the file is gone
   ESTALE; without CAP_DAC_READ_SEARCH EPERM. As root, in a tmpfs cwd.
   Runs on Linux the same. Prints "handletest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/capability.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("handletest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); bad = 1; } } while (0)

struct h { struct file_handle fh; unsigned char b[128]; };

static int get(const char *path, struct h *h, int *mnt, int flags)
{
    h->fh.handle_bytes = 128;
    return name_to_handle_at(AT_FDCWD, path, &h->fh, mnt, flags);
}

static int same(const struct h *a, const struct h *b)
{
    return a->fh.handle_bytes == b->fh.handle_bytes && a->fh.handle_type == b->fh.handle_type &&
           !memcmp(a->fh.f_handle, b->fh.f_handle, a->fh.handle_bytes);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    mkdir("ht", 0755);
    int fd = open("ht/a", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, "handle", 6) == 6, "make ht/a");
    close(fd);
    CHECK(link("ht/a", "ht/b") == 0, "link");
    fd = open("ht/c", O_CREAT | O_WRONLY, 0644);
    close(fd);
    struct h small;
    int mnt = -1;
    small.fh.handle_bytes = 0;
    CHECK(name_to_handle_at(AT_FDCWD, "ht/a", &small.fh, &mnt, 0) < 0 && errno == EOVERFLOW && small.fh.handle_bytes > 0,
          "a short buffer: EOVERFLOW with the size (%u)", small.fh.handle_bytes);
    struct h a, b, c, d;
    int ma, mb;
    CHECK(get("ht/a", &a, &ma, 0) == 0, "name_to_handle_at a");
    CHECK(get("ht/b", &b, &mb, 0) == 0 && same(&a, &b) && ma == mb, "a link: the same handle");
    CHECK(get("ht/c", &c, &mb, 0) == 0 && !same(&a, &c), "another file: another handle");
    struct statx sx;
    CHECK(statx(AT_FDCWD, "ht/a", 0, STATX_MNT_ID, &sx) == 0 && (sx.stx_mask & STATX_MNT_ID) &&
          sx.stx_mnt_id == (unsigned)ma, "mount id %d, statx's %llu", ma, (unsigned long long)sx.stx_mnt_id);
    int dirfd = open(".", O_RDONLY | O_DIRECTORY);
    int o = open_by_handle_at(dirfd, &a.fh, O_RDONLY);
    char buf[8] = { 0 };
    CHECK(o >= 0 && read(o, buf, 7) == 6 && !memcmp(buf, "handle", 6), "open_by_handle_at, read back");
    if (o >= 0)
        close(o);
    CHECK(get("ht", &d, &mb, 0) == 0, "a directory's handle");
    o = open_by_handle_at(dirfd, &d.fh, O_PATH | O_DIRECTORY);
    struct stat st1, st2;
    CHECK(o >= 0 && fstat(o, &st1) == 0 && stat("ht", &st2) == 0 && st1.st_ino == st2.st_ino, "the directory, O_PATH");
    if (o >= 0)
        close(o);
    unlink("ht/a");
    unlink("ht/b");
    o = open_by_handle_at(dirfd, &a.fh, O_RDONLY);
    CHECK(o < 0 && errno == ESTALE, "a file gone: ESTALE (%d)", o);
    pid_t p = fork();
    if (p == 0) {                       /* without CAP_DAC_READ_SEARCH */
        prctl(PR_CAPBSET_DROP, CAP_DAC_READ_SEARCH, 0, 0, 0);
        struct __user_cap_header_struct hd = { _LINUX_CAPABILITY_VERSION_3, 0 };
        struct __user_cap_data_struct cd[2];
        syscall(SYS_capget, &hd, cd);
        cd[0].effective &= ~(1u << CAP_DAC_READ_SEARCH);
        syscall(SYS_capset, &hd, cd);
        int r = open_by_handle_at(dirfd, &c.fh, O_RDONLY);
        _exit(r < 0 && errno == EPERM ? 0 : 1);
    }
    int stv;
    waitpid(p, &stv, 0);
    CHECK(WIFEXITED(stv) && WEXITSTATUS(stv) == 0, "without CAP_DAC_READ_SEARCH: EPERM");
    unlink("ht/c");
    rmdir("ht");
    /* on cgroup2: Linux's kernfs handle, 8 bytes (FILEID_KERNFS, 0xfe), the
       cgroup's id = its directory's inode number; asked with room for 8 (as
       systemd's cg_path_get_cgroupid); where cgroup2 is mounted */
    struct stat cs;
    if (stat("/sys/fs/cgroup/cgroup.controllers", &cs) == 0 && stat("/sys/fs/cgroup", &cs) == 0) {
        struct { unsigned int bytes; int type; unsigned long long id; } kh = { 8, 0, 0 };
        int mid;
        CHECK(syscall(SYS_name_to_handle_at, AT_FDCWD, "/sys/fs/cgroup", &kh, &mid, 0) == 0, "cgroup handle in 8 bytes: %s",
              strerror(errno));
        CHECK(kh.bytes == 8 && kh.type == 0xfe && kh.id == cs.st_ino, "kernfs handle: %u bytes, type %#x, id %llu (ino %llu)",
              kh.bytes, kh.type, kh.id, (unsigned long long)cs.st_ino);
    }
    if (!bad)
        printf("handletest: ok\n");
    return bad;
}

#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#define T(name, expr) do { errno = 0; long r_ = (long)(expr); int e_ = errno; printf("P %-26s %ld %d\n", name, r_ < 0 ? -1 : 0, r_ < 0 ? e_ : 0); } while (0)
int main(void)
{
    struct stat st; struct statx sx;
    close(open("/tmp/f1", O_CREAT | O_WRONLY, 0644));
    close(open("/tmp/f2", O_CREAT | O_WRONLY, 0644));
    int d = open("/tmp", O_PATH | O_DIRECTORY);
    T("stat file/", stat("/tmp/f1/", &st));
    T("lstat file/", lstat("/tmp/f1/", &st));
    T("statx file/ nofollow", statx(d, "f1/", AT_SYMLINK_NOFOLLOW, STATX_MNT_ID, &sx));
    T("open O_PATH file/", open("/tmp/f1/", O_PATH));
    T("openat O_PATH|NOFOLLOW f/", openat(d, "f1/", O_PATH | O_NOFOLLOW));
    T("bind", mount("/tmp/f1", "/tmp/f2", 0, MS_BIND, 0));
    T("stat bound/", stat("/tmp/f2/", &st));
    T("lstat bound/", lstat("/tmp/f2/", &st));
    T("statx bound/ nofollow", statx(d, "f2/", AT_SYMLINK_NOFOLLOW, STATX_MNT_ID, &sx));
    T("statx bound/ follow", statx(d, "f2/", 0, STATX_MNT_ID, &sx));
    T("openat O_PATH bound/", openat(d, "f2/", O_PATH | O_CLOEXEC));
    struct { unsigned b; int t; unsigned char h[128]; } fh = { 128 }; int mid;
    T("name_to_handle bound/", syscall(SYS_name_to_handle_at, d, "f2/", &fh, &mid, 0));
    T("name_to_handle file/", syscall(SYS_name_to_handle_at, d, "f1/", &fh, &mid, 0));
    T("faccessat bound/", faccessat(d, "f2/", F_OK, AT_SYMLINK_NOFOLLOW));
    umount("/tmp/f2");
    symlink("/tmp/f1", "/tmp/l1");
    T("lstat link/", lstat("/tmp/l1/", &st));
    printf("bindprobe: ok\n");
    return 0;
}

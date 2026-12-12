/* bwraptest: bubblewrap's sandbox setup, step by step, as root (bwrap.c:
   setup_newroot's start). glycin (gdk-pixbuf 2.44's image loaders) runs
   each loader so; "setting up newroot bind: Invalid argument" left XFCE's
   icons empty and its window list asserting. */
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

#ifndef MS_MGC_VAL
#define MS_MGC_VAL 0xC0ED0000
#endif

static int failed;

static int step(int r, const char *what)
{
    printf("bwraptest: %s: %s\n", what, r < 0 ? strerror(errno) : "ok");
    if (r < 0)
        failed = 1;
    return r;
}

static int child(void)
{
    const char *base = "/tmp/bwbase";
    if (step(unshare(CLONE_NEWNS), "unshare(NEWNS)") < 0)
        return 1;
    /* a tmpfs root, as pixx's image has (switch_root): pivot_root, as
       Linux's, refuses the initramfs's own root */
    mkdir("/tmp/bwroot", 0755);
    if (step(mount("tmpfs", "/tmp/bwroot", "tmpfs", 0, NULL), "tmpfs for a root") < 0 ||
        step(chroot("/tmp/bwroot"), "chroot to it") < 0 || step(chdir("/"), "chdir /") < 0)
        return 1;
    mkdir("/tmp", 0755);
    mkdir(base, 0755);
    close(open("/marker", O_CREAT | O_WRONLY, 0644));
    if (step(mount(NULL, "/", NULL, MS_SILENT | MS_SLAVE | MS_REC, NULL), "/ slave, recursive") < 0)
        return 1;
    if (step(mount("tmpfs", base, "tmpfs", MS_NODEV | MS_NOSUID, NULL), "tmpfs on base") < 0)
        return 1;
    if (step(chdir(base), "chdir base") < 0)
        return 1;
    step(mkdir("newroot", 0755), "mkdir newroot");
    if (step(mount("newroot", "newroot", NULL, MS_SILENT | MS_MGC_VAL | MS_BIND | MS_REC, NULL),
             "newroot bound on itself") < 0)
        return 1;
    step(mkdir("oldroot", 0755), "mkdir oldroot");
    if (step(syscall(SYS_pivot_root, base, "oldroot"), "pivot_root base oldroot") < 0)
        return 1;
    if (step(chdir("/"), "chdir /") < 0)
        return 1;
    if (step(mount("oldroot", "newroot", NULL, MS_SILENT | MS_BIND | MS_REC, NULL), "/ bound on newroot") < 0)
        return 1;
    if (step(mount("none", "newroot", NULL, MS_SILENT | MS_BIND | MS_REMOUNT | MS_RDONLY, NULL),
             "newroot read-only") < 0)
        return 1;
    step(umount2("oldroot", MNT_DETACH), "oldroot detached");
    if (step(chdir("/newroot"), "chdir newroot") < 0)
        return 1;
    if (step(syscall(SYS_pivot_root, ".", "."), "pivot_root . .") < 0)
        return 1;
    step(umount2(".", MNT_DETACH), "old root detached");
    step(chdir("/"), "chdir /");
    struct stat st;
    step(stat("/marker", &st), "the old root seen in the new one");
    return failed;
}

int main(void)
{
    /* bwrap --dev: /dev/full among the nodes it binds (zeros read, writes ENOSPC) */
    int fd = open("/dev/full", O_RDWR);
    char z[8] = {1};
    errno = 0;
    int full = fd >= 0 && read(fd, z, sizeof z) == sizeof z && !z[0] && write(fd, "x", 1) < 0 && errno == ENOSPC;
    printf("bwraptest: /dev/full: %s\n", full ? "ok" : "FAIL");
    if (fd >= 0)
        close(fd);
    /* each case in a child: its namespace goes with it */
    pid_t p = fork();
    if (p == 0) {
        int r = child();
        fflush(stdout);
        _exit(r);
    }
    int st = 0;
    waitpid(p, &st, 0);
    int ok = full && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf(ok ? "bwraptest: ok\n" : "bwraptest: FAIL\n");
    return !ok;
}

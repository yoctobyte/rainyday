/* Rainyday: autofs as systemd's .automount drives it (protocol 5, a
   direct mount, /dev/autofs's dev-ioctls). The test is the daemon: it
   mounts autofs on a pipe, opens the mount with OPENMOUNT, and a child in
   another process group looks inside: stat does not trigger; open of a
   file in it sends a missing_direct packet and waits; the daemon mounts a
   tmpfs on it, puts the file there, says READY, and the child reads it.
   FAIL: the child's ENOENT. A pipe nobody reads: catatonic, ENOENT, no
   hang. ASKUMOUNT, ISMOUNTPOINT, PROTOVER. As root, cwd a tmpfs. Runs on
   Linux the same (autofs loaded). Prints "autofstest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/auto_dev-ioctl.h>
#include <linux/auto_fs.h>
#include <linux/magic.h>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("autofstest: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); bad = 1; } } while (0)

static int devfd;

static int dev_ioctl(unsigned long req, struct autofs_dev_ioctl *p, int ioctlfd, const char *path)
{
    size_t pl = path ? strlen(path) + 1 : 0;
    init_autofs_dev_ioctl(p);
    p->size = AUTOFS_DEV_IOCTL_SIZE + pl;
    p->ioctlfd = ioctlfd;
    if (path)
        memcpy(p->path, path, pl);
    return ioctl(devfd, req, p);
}

/* an autofs mount at dir; its ioctl fd; the pipe's read end */
static int automount(const char *dir, int *rd)
{
    int p[2];
    if (pipe(p) < 0)
        return -1;
    char o[128];
    snprintf(o, sizeof o, "fd=%d,pgrp=%d,minproto=5,maxproto=5,direct", p[1], (int)getpgrp());
    mkdir(dir, 0755);
    if (mount("test-automount", dir, "autofs", 0, o) < 0)
        return -1;
    close(p[1]);
    *rd = p[0];
    struct stat st;
    if (stat(dir, &st) < 0)
        return -1;
    char buf[AUTOFS_DEV_IOCTL_SIZE + 256];
    struct autofs_dev_ioctl *a = (void *)buf;
    a->openmount.devid = 0;
    init_autofs_dev_ioctl(a);
    size_t pl = strlen(dir) + 1;
    a->size = AUTOFS_DEV_IOCTL_SIZE + pl;
    a->openmount.devid = (unsigned)st.st_dev;
    memcpy(a->path, dir, pl);
    if (ioctl(devfd, AUTOFS_DEV_IOCTL_OPENMOUNT, a) < 0)
        return -1;
    return a->ioctlfd;
}

/* a child in a group of its own: open dir/name, read it; exit 0 when it says "hi" */
static pid_t looker(const char *path, int want_errno)
{
    pid_t c = fork();
    if (c == 0) {
        setpgid(0, 0);
        alarm(10);
        struct stat st;
        char d[64];
        snprintf(d, sizeof d, "%.*s", (int)(strchr(path, '/') - path), path);
        if (stat(d, &st) < 0)           /* (no trigger: returns at once) */
            _exit(3);
        int fd = open(path, O_RDONLY);
        if (want_errno)
            _exit(fd < 0 && errno == want_errno ? 0 : 4);
        char b[8] = { 0 };
        _exit(fd >= 0 && read(fd, b, 7) == 2 && !memcmp(b, "hi", 2) ? 0 : 5);
    }
    return c;
}

static int done(pid_t c)
{
    int st;
    waitpid(c, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    devfd = open("/dev/autofs", O_RDONLY | O_CLOEXEC);
    if (devfd < 0) {
        printf("autofstest: no /dev/autofs (errno %d)\n", errno);
        return 1;
    }
    char buf[AUTOFS_DEV_IOCTL_SIZE + 256];
    struct autofs_dev_ioctl *a = (void *)buf;
    CHECK(dev_ioctl(AUTOFS_DEV_IOCTL_VERSION, a, -1, 0) == 0 && a->ver_major == 1, "VERSION");
    int rd, ifd = automount("am", &rd);
    CHECK(ifd >= 0, "mount and OPENMOUNT");
    if (ifd < 0)
        return 1;
    CHECK(dev_ioctl(AUTOFS_DEV_IOCTL_PROTOVER, a, ifd, 0) == 0 && a->protover.version == 5, "PROTOVER %u", a->protover.version);
    init_autofs_dev_ioctl(a);
    a->ioctlfd = ifd;
    a->timeout.timeout = 300;
    CHECK(ioctl(devfd, AUTOFS_DEV_IOCTL_TIMEOUT, a) == 0, "TIMEOUT");
    CHECK(dev_ioctl(AUTOFS_DEV_IOCTL_ISMOUNTPOINT, a, -1, "am") > 0 && a->ismountpoint.out.magic == AUTOFS_SUPER_MAGIC,
          "ISMOUNTPOINT magic %#x", a->ismountpoint.out.magic);
    /* the missing case: mounted, READY */
    pid_t c = looker("am/hello", 0);
    union autofs_v5_packet_union pk;
    ssize_t n = read(rd, &pk, sizeof pk);
    CHECK(n == (ssize_t)sizeof pk.v5_packet && pk.hdr.proto_version == 5 && pk.hdr.type == autofs_ptype_missing_direct &&
          pk.v5_packet.pid == (unsigned)c, "the packet (%zd, type %d, pid %u)", n, pk.hdr.type, pk.v5_packet.pid);
    CHECK(mount("tmpfs", "am", "tmpfs", 0, 0) == 0, "the daemon mounts over it");
    int fd = open("am/hello", O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0 && write(fd, "hi", 2) == 2, "the file put there");
    close(fd);
    CHECK(dev_ioctl(AUTOFS_DEV_IOCTL_ASKUMOUNT, a, ifd, 0) == 0 && a->askumount.may_umount == 0, "ASKUMOUNT: busy");
    init_autofs_dev_ioctl(a);
    a->ioctlfd = ifd;
    a->ready.token = pk.v5_packet.wait_queue_token;
    CHECK(ioctl(devfd, AUTOFS_DEV_IOCTL_READY, a) == 0, "READY");
    CHECK(done(c) == 0, "the child read what was mounted");
    umount("am");
    CHECK(dev_ioctl(AUTOFS_DEV_IOCTL_ASKUMOUNT, a, ifd, 0) == 0 && a->askumount.may_umount == 1, "ASKUMOUNT: free");
    /* FAIL: ENOENT */
    c = looker("am/hello", ENOENT);
    n = read(rd, &pk, sizeof pk);
    init_autofs_dev_ioctl(a);
    a->ioctlfd = ifd;
    a->fail.token = pk.v5_packet.wait_queue_token;
    a->fail.status = -ENOENT;
    CHECK(n > 0 && ioctl(devfd, AUTOFS_DEV_IOCTL_FAIL, a) == 0, "FAIL");
    CHECK(done(c) == 0, "FAIL: ENOENT for the child");
    /* nobody reading: catatonic */
    close(rd);
    signal(SIGPIPE, SIG_IGN);
    c = looker("am/hello", ENOENT);
    CHECK(done(c) == 0, "a pipe nobody reads: ENOENT, no hang");
    close(ifd);
    CHECK(umount("am") == 0, "umount the automount");
    rmdir("am");
    if (!bad)
        printf("autofstest: ok\n");
    return bad;
}

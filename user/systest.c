/* Rainyday: the smaller system calls. Scheduling policy (sched_* and the
   real-time policies, honoured: a FIFO thread runs before a normal one),
   personality, mlock and kin, getcpu, membarrier, preadv/pwritev and their
   2 forms, copy_file_range, fallocate, and extended attributes refused as
   on a filesystem without them. Run as root.
   Prints "systest: ok".   systest [DIR] (default /tmp) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/membarrier.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("systest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char path[256], path2[256];

    /* scheduling policy */
    struct sched_param sp = { 0 };
    check("getscheduler", sched_getscheduler(0) == SCHED_OTHER);
    check("priority range", sched_get_priority_max(SCHED_FIFO) == 99 &&
                            sched_get_priority_min(SCHED_RR) == 1 &&
                            sched_get_priority_max(SCHED_OTHER) == 0);
    check("bad policy", sched_get_priority_max(42) == -1 && errno == EINVAL);
    sp.sched_priority = 10;
    check("OTHER with a priority", sched_setscheduler(0, SCHED_OTHER, &sp) == -1 && errno == EINVAL);
    struct timespec ts;
    check("rr_get_interval", sched_rr_get_interval(0, &ts) == 0);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    check("setaffinity cpu0", sched_setaffinity(0, sizeof set, &set) == 0);
    check("getcpu", sched_getcpu() == 0);

    /* a FIFO child runs before its normal parent: it spins without
       yielding, then writes; the parent, runnable all along, writes after */
    int p[2];
    check("pipe", pipe(p) == 0);
    pid_t c = fork();
    if (c == 0) {
        struct sched_param r = { .sched_priority = 50 };
        if (sched_setscheduler(0, SCHED_FIFO, &r) != 0)
            _exit(2);
        if (sched_getscheduler(0) != SCHED_FIFO)
            _exit(3);
        struct sched_param got;
        if (sched_getparam(0, &got) != 0 || got.sched_priority != 50)
            _exit(4);
        volatile unsigned long x = 0;
        for (unsigned long i = 0; i < 50000000UL; i++)
            x += i;
        if (write(p[1], "c", 1) != 1)
            _exit(5);
        _exit(0);
    }
    usleep(1000);                       /* the child is set up and spinning */
    check("write p", write(p[1], "p", 1) == 1);
    int st;
    waitpid(c, &st, 0);
    if (geteuid() == 0) {               /* real-time policies need root */
        check("FIFO child", WIFEXITED(st) && WEXITSTATUS(st) == 0);
        char order[3] = "";
        check("read order", read(p[0], order, 2) == 2);
        if (sysconf(_SC_NPROCESSORS_ONLN) == 1) {   /* with more CPUs both run at once */
            if (strcmp(order, "cp") != 0)
                printf("systest: order %s\n", order);
            check("the FIFO thread ran first", strcmp(order, "cp") == 0);
        }
    }
    close(p[0]);
    close(p[1]);

    /* personality */
    int old = personality(0xffffffff);
    check("personality query", old == PER_LINUX);
    check("personality set", personality(PER_LINUX | ADDR_NO_RANDOMIZE) == PER_LINUX &&
                             personality(0xffffffff) == (PER_LINUX | ADDR_NO_RANDOMIZE));
    personality(PER_LINUX);

    /* mlock */
    char *m = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check("mlock", mlock(m, 8192) == 0 && munlock(m, 8192) == 0);
    check("mlockall", mlockall(MCL_CURRENT) == 0 && munlockall() == 0);
    check("mlockall bad", mlockall(0) == -1 && errno == EINVAL);

    /* membarrier */
    long mb = syscall(SYS_membarrier, MEMBARRIER_CMD_QUERY, 0, 0);
    check("membarrier query", mb > 0 && (mb & MEMBARRIER_CMD_PRIVATE_EXPEDITED));
    check("unregistered", syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0, 0) == -1 &&
                          errno == EPERM);
    check("register", syscall(SYS_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED, 0, 0) == 0 &&
                      syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0, 0) == 0);

    /* preadv / pwritev */
    snprintf(path, sizeof path, "%s/systest.a", dir);
    snprintf(path2, sizeof path2, "%s/systest.b", dir);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    check("open a", fd >= 0);
    char x1[] = "hello ", x2[] = "world";
    struct iovec w[2] = { { x1, 6 }, { x2, 5 } };
    check("pwritev", pwritev(fd, w, 2, 100) == 11);
    check("offset untouched", lseek(fd, 0, SEEK_CUR) == 0);
    char r1[6], r2[5];
    struct iovec r[2] = { { r1, 6 }, { r2, 5 } };
    check("preadv", preadv(fd, r, 2, 100) == 11 && memcmp(r1, "hello ", 6) == 0 &&
                    memcmp(r2, "world", 5) == 0);
    check("preadv2 at -1", preadv2(fd, r, 1, -1, 0) == 6 && lseek(fd, 0, SEEK_CUR) == 6);
    check("pwritev2 flags", pwritev2(fd, w, 1, 0, 0x1000) == -1 && errno == EOPNOTSUPP);

    /* copy_file_range */
    int fd2 = open(path2, O_RDWR | O_CREAT | O_TRUNC, 0644);
    loff_t in = 100, out = 3;
    check("copy_file_range", copy_file_range(fd, &in, fd2, &out, 11, 0) == 11 && in == 111 && out == 14);
    char back[16] = "";
    check("copied", pread(fd2, back, 11, 3) == 11 && memcmp(back, "hello world", 11) == 0);
    check("copy flags", copy_file_range(fd, 0, fd2, 0, 1, 1) == -1 && errno == EINVAL);

    /* fallocate */
    struct stat sb;
    check("fallocate", fallocate(fd2, 0, 0, 100000) == 0 && fstat(fd2, &sb) == 0 && sb.st_size == 100000);
    check("keep size", fallocate(fd2, FALLOC_FL_KEEP_SIZE, 0, 200000) == 0 && fstat(fd2, &sb) == 0 &&
                       sb.st_size == 100000);
    check("still the data", pread(fd2, back, 11, 3) == 11 && memcmp(back, "hello world", 11) == 0);
    char z = 1;
    check("zeros after", pread(fd2, &z, 1, 99999) == 1 && z == 0);
    close(fd);
    close(fd2);

    /* extended attributes: none here */
    char v[8];
    check("getxattr", getxattr(path, "user.x", v, sizeof v) == -1 &&
                      (errno == EOPNOTSUPP || errno == ENODATA));
    check("getxattr missing file", getxattr("/no/such", "user.x", v, sizeof v) == -1 && errno == ENOENT);
    unlink(path);
    unlink(path2);

    if (!bad)
        printf("systest: ok\n");
    return bad;
}

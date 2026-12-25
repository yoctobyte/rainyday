/* Rainyday: mprotect while a page is read back from swap (ticket 0216). A
   fault on a page that is on the disk sleeps; when another thread makes the
   region read-only meanwhile, the page must come in read-only, not as the
   region was when the fault began. A swap area on a loop device, zswap off
   (so that pages are on the disk), a cgroup smaller than the region: one
   thread reads the pages in turn, the other says PROT_READ in between, and
   the page then under way is written: SIGSEGV, or it is wrong.
   As root. Prints "swapprottest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/loop.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <time.h>
#include <unistd.h>

#define PG 4096UL
#define PAGES 3072UL                    /* 12 MiB, in 4 */
#define DISK 8192UL
#define ROUNDS 400                      /* or as many as go in 20 s */
#define CG "/tmp/spcg"
#define ZS "/sys/module/zswap/parameters/enabled"

static int bad;
static void check(const char *what, int ok)
{
    if (!ok) {
        printf("swapprottest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    int r = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1;
    if (fd >= 0)
        close(fd);
    return r;
}

static uint8_t *m;
static volatile unsigned long at;       /* the page the reader is at */
static volatile int stop;
static volatile unsigned long wrong;

static void *reader(void *arg)
{
    (void)arg;
    for (unsigned long i = 0; !stop; i++) {
        at = i;
        if (*(volatile unsigned long *)(m + i % PAGES * PG) != i % PAGES + 1)
            wrong++;
    }
    return 0;
}

static sigjmp_buf out;
static void on_segv(int s) { (void)s; siglongjmp(out, 1); }

int main(void)
{
    static uint8_t page[PG];
    char dev[32], me[16];
    setvbuf(stdout, 0, _IONBF, 0);
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    mkdir("/tmp/spt", 0755);
    check("a tmpfs", mount("tmpfs", "/tmp/spt", "tmpfs", 0, "size=64m") == 0);
    int f = open("/tmp/spt/disk", O_RDWR | O_CREAT, 0600);
    for (unsigned long i = 0; i < DISK; i++)
        if (write(f, page, PG) != (ssize_t)PG)
            check("the disk's file", 0), i = DISK;
    int ctl = open("/dev/loop-control", O_RDWR), k = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    snprintf(dev, sizeof dev, "/dev/loop%d", k);
    int l = open(dev, O_RDWR);
    check("a loop device", l >= 0 && ioctl(l, LOOP_SET_FD, f) == 0);
    /* (a loop device's file is in RAM: its reads do not sleep. A disk of
       exactly this size, QEMU's -drive for this test, is used instead) */
    int v = open("/dev/vda", O_RDWR);
    if (v >= 0 && lseek(v, 0, SEEK_END) == (off_t)(DISK * PG)) {
        ioctl(l, LOOP_CLR_FD, 0);
        close(l);
        l = v;
        strcpy(dev, "/dev/vda");
    }
    printf("swapprottest: on %s\n", dev);
    uint32_t head[2] = { 1, DISK - 1 };
    memcpy(page + 1024, head, sizeof head);
    memcpy(page + PG - 10, "SWAPSPACE2", 10);
    check("its header", pwrite(l, page, PG, 0) == (ssize_t)PG && fsync(l) == 0);
    check("zswap off", put(ZS, "N") == 0);
    check("swapon", swapon(dev, 0) == 0);
    mkdir(CG, 0755);
    check("cgroup2", mount("cgroup2", CG, "cgroup2", 0, 0) == 0 || errno == EBUSY);
    put(CG "/cgroup.subtree_control", "+memory");
    mkdir(CG "/p", 0755);
    check("memory.max", put(CG "/p/memory.max", "4M") == 0);
    snprintf(me, sizeof me, "%d", getpid());
    check("in it", put(CG "/p/cgroup.procs", me) == 0);
    if (bad)
        return 1;

    m = mmap(0, PAGES * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (unsigned long i = 0; i < PAGES; i++)
        for (unsigned long w = 0; w < PG / sizeof(long); w++)
            ((unsigned long *)(m + i * PG))[w] = i + 1 + w * 2654435761u;
    puts("swapprottest: 12 MiB written in a cgroup of 4");
    signal(SIGSEGV, on_segv);
    time_t t0 = time(0);
    pthread_t t;
    check("a thread", pthread_create(&t, 0, reader, 0) == 0);
    volatile unsigned long writable = 0, waited = 0;
    volatile int r;
    for (r = 0; r < ROUNDS && time(0) < t0 + 20; r++) {
        usleep(200 + (unsigned)rand() % 3000);
        unsigned long i = at;
        check("PROT_READ", mprotect(m, PAGES * PG, PROT_READ) == 0);
        waited += at == i;              /* (it was still under way) */
        while (at == i)
            usleep(100);
        for (unsigned long j = i; j < i + 2; j++) {
            volatile unsigned long *p = (volatile unsigned long *)(m + j % PAGES * PG);
            if (sigsetjmp(out, 1) == 0) {
                *p = j % PAGES + 1;     /* (what is there) */
                writable++;
            }
        }
        check("PROT_WRITE", mprotect(m, PAGES * PG, PROT_READ | PROT_WRITE) == 0);
    }
    stop = 1;
    pthread_join(t, 0);
    printf("swapprottest: %d times read-only, %lu with a page under way; %lu writes went through, %lu pages wrong\n",
           r, waited, writable, wrong);
    check("a read-only region's page written", writable == 0);
    check("the pages' contents", wrong == 0);
    munmap(m, PAGES * PG);
    put(CG "/cgroup.procs", me);
    rmdir(CG "/p");
    check("swapoff", swapoff(dev) == 0);
    put(ZS, "Y");
    ioctl(l, LOOP_CLR_FD, 0);
    close(l);
    close(f);
    umount("/tmp/spt");
    umount(CG);
    puts(bad ? "swapprottest: FAIL" : "swapprottest: ok");
    return bad;
}

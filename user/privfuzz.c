/* Rainyday: random block and loop calls as root (ticket 0159), where
   user/fuzz.c's uid-1000 generations cannot reach. An 8 MiB file on tmpfs
   with an MBR, eight loop devices; two workers, each with its own seed,
   make random calls for SECS seconds:
     loop-control's GET_FREE/ADD/REMOVE; on /dev/loopN SET_FD, CLR_FD,
     SET_STATUS64 (flags PARTSCAN, AUTOCLEAR, READ_ONLY; offsets, limits),
     GET_STATUS64, CONFIGURE, SET_BLOCK_SIZE, SET_CAPACITY, SET_DIRECT_IO,
     BLKRRPART, BLKPG add/del/resize, BLKGETSIZE64, BLKSSZGET, BLKFLSBUF,
     FIEMAP, and any ioctl number with a buffer of random bytes; reads and
     writes of the loops and their partitions; their sysfs files read; a
     read-only ext2 mount tried and taken down; the file's partition table
     rewritten with random entries (each rescan parses a hostile table).
   The supervisor watches the workers' counts: none moving for 20 s is a
   hang (the last call printed). At the end every loop is cleared. Prints
   "privfuzz: ok (N calls)". Root.
       privfuzz [SECS [SEED]] (default 20, the time: printed) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/blkpg.h>
#include <linux/fiemap.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NLOOP 8
#define FILESZ (8 << 20)
#define NW 2

struct shared {
    volatile uint64_t count[NW];
    volatile int last_op[NW];
    volatile uint64_t last_arg[NW][3];
};
static struct shared *sh;
static uint64_t rs;

static uint64_t rnd(void)
{
    rs ^= rs >> 12, rs ^= rs << 25, rs ^= rs >> 27;
    return rs * 0x2545F4914F6CDD1DULL;
}

static uint64_t pick_off(void)
{
    switch (rnd() % 6) {
    case 0: return 0;
    case 1: return (rnd() % 64) * 512;
    case 2: return (rnd() % 16) * 4096;
    case 3: return rnd() % FILESZ;
    case 4: return FILESZ - 512;
    default: return rnd();
    }
}

static void write_mbr(int f)
{
    uint8_t s[512];
    memset(s, 0, sizeof s);
    for (int i = 0; i < 4; i++) {
        uint8_t *e = s + 446 + 16 * i;
        int kind = (int)(rnd() % 4);
        e[4] = kind == 0 ? 0 : kind == 1 ? 0x83 : kind == 2 ? 0x05 : (uint8_t)rnd();
        uint32_t start = rnd() % 3 ? (uint32_t)(rnd() % 16384) : (uint32_t)rnd();
        uint32_t len = rnd() % 3 ? (uint32_t)(rnd() % 16384) : (uint32_t)rnd();
        memcpy(e + 8, &start, 4);
        memcpy(e + 12, &len, 4);
    }
    s[510] = 0x55, s[511] = 0xAA;
    if (rnd() % 8 == 0)
        s[510] = (uint8_t)rnd();
    (void)!pwrite(f, s, sizeof s, rnd() % 4 ? 0 : (off_t)(rnd() % 64) * 512);
}

static int open_loop(int n, int part)
{
    char p[64];
    if (part)
        snprintf(p, sizeof p, "/dev/loop%dp%d", n, part);
    else
        snprintf(p, sizeof p, "/dev/loop%d", n);
    int fl = rnd() % 3 == 0 ? O_RDONLY : O_RDWR;
    if (rnd() % 4 == 0)
        fl |= O_EXCL;
    return open(p, fl);
}

static void sysfs_read(int n)
{
    static const char *leaf[] = { "uevent", "size", "dev", "partscan", "ext_range", "ro", "removable",
                                  "queue/logical_block_size", "queue/physical_block_size",
                                  "loop/partscan", "loop/offset", "loop/sizelimit", "loop/backing_file",
                                  "start", "partition" };
    char p[128], b[512];
    int part = (int)(rnd() % 5);
    if (part)
        snprintf(p, sizeof p, "/sys/block/loop%d/loop%dp%d/%s", n, n, part, leaf[rnd() % 15]);
    else
        snprintf(p, sizeof p, "/sys/block/loop%d/%s", n, leaf[rnd() % 15]);
    int f = open(p, O_RDONLY);
    if (f >= 0) {
        (void)!read(f, b, sizeof b);
        close(f);
    }
}

static void worker(int w, uint64_t seed, int file, time_t end)
{
    rs = seed * 0x9E3779B97F4A7C15ULL + (uint64_t)w * 0xBF58476D1CE4E5B9ULL + 1;
    static uint8_t buf[65536];
    int held[16];
    int nheld = 0;
    while (time(0) < end) {
        int op = (int)(rnd() % 20);
        int n = (int)(rnd() % NLOOP);
        sh->last_op[w] = op;
        sh->last_arg[w][0] = (uint64_t)n;
        for (int i = 0; i < (int)sizeof buf; i += 8)
            *(uint64_t *)(buf + i) = rnd();
        int d = -1;
        if (op >= 2 && op != 17 && op != 18) {
            d = open_loop(n, rnd() % 4 == 0 ? (int)(rnd() % 5) : 0);
            if (d < 0) {
                sh->count[w]++;
                continue;
            }
        }
        switch (op) {
        case 0: {
            int c = open("/dev/loop-control", O_RDWR);
            if (c >= 0) {
                int k = (int)(rnd() % 3);
                ioctl(c, k == 0 ? LOOP_CTL_GET_FREE : k == 1 ? LOOP_CTL_ADD : LOOP_CTL_REMOVE, rnd() % (NLOOP + 2));
                close(c);
            }
            break;
        }
        case 1:
            sysfs_read(n);
            break;
        case 2:
            ioctl(d, LOOP_SET_FD, rnd() % 4 ? file : (int)(rnd() % 16));
            break;
        case 3:
            ioctl(d, LOOP_CLR_FD, 0);
            break;
        case 4: {
            struct loop_info64 li;
            memset(&li, 0, sizeof li);
            if (rnd() % 2)
                ioctl(d, LOOP_GET_STATUS64, &li);
            uint32_t fl[] = { 0, LO_FLAGS_PARTSCAN, LO_FLAGS_AUTOCLEAR, LO_FLAGS_READ_ONLY,
                              LO_FLAGS_PARTSCAN | LO_FLAGS_AUTOCLEAR, (uint32_t)rnd() };
            li.lo_flags = fl[rnd() % 6];
            if (rnd() % 2)
                li.lo_offset = pick_off();
            if (rnd() % 3 == 0)
                li.lo_sizelimit = pick_off();
            sh->last_arg[w][1] = li.lo_offset, sh->last_arg[w][2] = li.lo_sizelimit;
            ioctl(d, LOOP_SET_STATUS64, &li);
            break;
        }
        case 5: {
            struct loop_config c;
            memset(&c, 0, sizeof c);
            c.fd = rnd() % 4 ? (uint32_t)file : (uint32_t)(rnd() % 16);
            uint32_t bs[] = { 0, 512, 1024, 2048, 4096, 8192, 513, (uint32_t)rnd() };
            c.block_size = bs[rnd() % 8];
            c.info.lo_flags = rnd() % 2 ? LO_FLAGS_PARTSCAN : (uint32_t)(rnd() & 0x1F);
            c.info.lo_offset = rnd() % 2 ? 0 : pick_off();
            sh->last_arg[w][1] = c.block_size, sh->last_arg[w][2] = c.info.lo_offset;
            ioctl(d, LOOP_CONFIGURE, &c);
            break;
        }
        case 6: {
            unsigned long bs[] = { 512, 1024, 2048, 4096, 8192, 0, 3000 };
            ioctl(d, LOOP_SET_BLOCK_SIZE, bs[rnd() % 7]);
            break;
        }
        case 7:
            ioctl(d, rnd() % 2 ? LOOP_SET_CAPACITY : LOOP_SET_DIRECT_IO, rnd() % 2);
            break;
        case 8:
            ioctl(d, BLKRRPART, 0);
            break;
        case 9: {
            struct blkpg_partition pt;
            memset(&pt, 0, sizeof pt);
            pt.pno = (int)(rnd() % 8);
            pt.start = (long long)(rnd() % 2 ? (rnd() % 64) * 512 : pick_off());
            pt.length = (long long)(rnd() % 2 ? (rnd() % 64 + 1) * 512 : pick_off());
            struct blkpg_ioctl_arg a = { .op = (int)(rnd() % 4), .datalen = sizeof pt, .data = &pt };
            if (rnd() % 8 == 0)
                a.datalen = (int)(rnd() % 256);
            if (rnd() % 16 == 0)
                a.data = (void *)(uintptr_t)rnd();
            sh->last_arg[w][1] = (uint64_t)pt.start, sh->last_arg[w][2] = (uint64_t)pt.length;
            ioctl(d, BLKPG, &a);
            break;
        }
        case 10: {
            uint64_t sz;
            int ssz;
            ioctl(d, BLKGETSIZE64, &sz);
            ioctl(d, BLKSSZGET, &ssz);
            ioctl(d, BLKFLSBUF, 0);
            break;
        }
        case 11: {
            struct fiemap *fm = (struct fiemap *)buf;
            fm->fm_start = pick_off();
            fm->fm_length = rnd();
            fm->fm_extent_count = (uint32_t)(rnd() % 32);
            ioctl(rnd() % 2 ? d : file, FS_IOC_FIEMAP, fm);
            break;
        }
        case 12: {
            unsigned long nr = rnd() % 2 ? (0x1200 | (rnd() & 0xFF)) : rnd() % 3 ? (0x4C00 | (rnd() & 0xFF))
                             : (unsigned long)(uint32_t)rnd();
            sh->last_arg[w][1] = nr;
            ioctl(d, nr, rnd() % 8 ? (void *)buf : (void *)(uintptr_t)rnd());
            break;
        }
        case 13:
        case 14: {
            size_t len = rnd() % 3 ? (size_t)(rnd() % 8 + 1) * 512 : (size_t)(rnd() % sizeof buf);
            off_t off = (off_t)(pick_off() & 0x7FFFFFFFFFFFULL);
            sh->last_arg[w][1] = (uint64_t)off, sh->last_arg[w][2] = len;
            if (op == 13)
                (void)!pread(d, buf, len, off);
            else
                (void)!pwrite(d, buf, len, off);
            break;
        }
        case 15:
            if (nheld < 16) {
                held[nheld++] = d;     /* kept open a while: busy partitions, held loops */
                d = -1;
            }
            break;
        case 16: {
            char p[64];
            snprintf(p, sizeof p, "/mnt/w%d", w);
            snprintf((char *)buf, 64, "/dev/loop%d%s", n, rnd() % 2 ? "p1" : "");
            if (mount((char *)buf, p, "ext2", MS_RDONLY, 0) == 0)
                umount2(p, rnd() % 2 ? MNT_DETACH : 0);
            break;
        }
        case 17:
            if (nheld)
                close(held[--nheld]);
            break;
        case 18:
            write_mbr(file);
            break;
        default:
            fsync(d);
            break;
        }
        if (d >= 0)
            close(d);
        sh->count[w]++;
    }
    _exit(0);
}

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 20;
    uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 0) : (uint64_t)time(0);
    printf("privfuzz: seed %llu\n", (unsigned long long)seed);
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    mkdir("/mnt", 0755);
    for (int w = 0; w < NW; w++) {
        char p[32];
        snprintf(p, sizeof p, "/mnt/w%d", w);
        mkdir(p, 0755);
    }
    int file = open("/tmp/privfuzz.img", O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (file < 0 || ftruncate(file, FILESZ) < 0) {
        printf("privfuzz: FAIL backing file (errno %d)\n", errno);
        return 1;
    }
    rs = seed;
    write_mbr(file);
    int c = open("/dev/loop-control", O_RDWR);
    for (int i = 0; c >= 0 && i < NLOOP; i++)
        ioctl(c, LOOP_CTL_ADD, i);
    sh = mmap(0, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    time_t end = time(0) + secs;
    pid_t pid[NW];
    for (int w = 0; w < NW; w++)
        if ((pid[w] = fork()) == 0)
            worker(w, seed, file, end);
    uint64_t seen[NW] = { 0 };
    int still = 0, bad = 0;
    while (time(0) < end + 25) {
        sleep(5);
        int alive = 0, moved = 0;
        for (int w = 0; w < NW; w++) {
            if (waitpid(pid[w], 0, WNOHANG) == 0)
                alive++;
            else
                pid[w] = 0;
            if (sh->count[w] != seen[w])
                moved = 1, seen[w] = sh->count[w];
        }
        if (!alive)
            break;
        still = moved ? 0 : still + 5;
        if (still >= 20) {
            for (int w = 0; w < NW; w++)
                if (pid[w])
                    printf("privfuzz: HANG worker %d (seed %llu), op %d, args %#llx %#llx %#llx, after %llu calls\n",
                           w, (unsigned long long)seed, sh->last_op[w], (unsigned long long)sh->last_arg[w][0],
                           (unsigned long long)sh->last_arg[w][1], (unsigned long long)sh->last_arg[w][2],
                           (unsigned long long)sh->count[w]);
            bad = 1;
            break;
        }
    }
    for (int w = 0; w < NW; w++)
        if (pid[w]) {
            kill(pid[w], SIGKILL);
            waitpid(pid[w], 0, 0);
        }
    /* every loop cleared (held only by what the workers left: closed now) */
    for (int i = 0; i < NLOOP; i++) {
        char p[32];
        snprintf(p, sizeof p, "/dev/loop%d", i);
        int d = open(p, O_RDWR);
        if (d >= 0) {
            ioctl(d, LOOP_CLR_FD, 0);
            close(d);
        }
    }
    for (int w = 0; w < NW; w++) {
        char p[32];
        snprintf(p, sizeof p, "/mnt/w%d", w);
        umount2(p, MNT_DETACH);
    }
    if (!bad)
        printf("privfuzz: ok (%llu calls)\n", (unsigned long long)(sh->count[0] + sh->count[1]));
    return bad;
}

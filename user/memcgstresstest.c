/* memcgstresstest: the cgroup v2 memory controller at its limits, a few
   minutes (0208). Three cgroups of 8 MiB under one of 20 MiB, each with
   hogs that fork, touch far more than they may have, write tmpfs files
   and exit, killed by the OOM killer over and over; memory.oom.group
   turned on and off meanwhile, processes moved between the cgroups, and a
   fourth cgroup made and removed again and again. Outside them, a keeper
   holds 16 MiB of its own and checks it all along. Run with no swap,
   then with zram; with several CPUs (QEMU_EXTRA="-smp 4").
   After: nobody outside the cgroups killed; the keeper's pages as written;
   OOM kills counted; every cgroup's memory.current and memory.swap.current
   back to 0 once its processes are gone and its files removed (a page
   counted and never let go would stay); all removed. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PG 4096UL
#define MB (1UL << 20)
#define CG "/tmp/mcg"
#define GROUPS 3
#define HOGS 3

static int fails;

static void check(const char *what, int ok)
{
    printf("memcgstresstest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
}

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1;
    close(fd);
    return r;
}

static long get(const char *path, const char *key)
{
    static char b[4096];
    int fd = open(path, O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n <= 0)
        return -1;
    b[n] = 0;
    if (!key)
        return atol(b);
    for (char *l = b; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : 0)
        if (!strncmp(l, key, strlen(key)) && l[strlen(key)] == ' ')
            return atol(l + strlen(key) + 1);
    return -1;
}

static void join(const char *dir, pid_t pid)
{
    char p[96], v[16];
    snprintf(p, sizeof p, "%s/cgroup.procs", dir);
    snprintf(v, sizeof v, "%d", pid);
    put(p, v);
}

static uint64_t rs;

static uint64_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return rs;
}

/* a hog: forks a child or two, each touching up to 24 MiB, writing a tmpfs
   file, mapping and unmapping; again and again till the end */
static void hog(int g, int h, time_t end)
{
    rs = 0x9e3779b9u * (uint64_t)(g * 16 + h + 1) ^ (uint64_t)getpid();
    char f[64];
    snprintf(f, sizeof f, "/tmp/mcgfs/g%dh%d", g, h);
    while (time(0) < end) {
        pid_t c = fork();
        if (c == 0) {
            size_t n = (4 + rnd() % 21) * MB;
            uint8_t *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (m == MAP_FAILED)
                _exit(3);
            for (size_t i = 0; i < n; i += PG)
                m[i] = (uint8_t)(i >> 12);
            if (rnd() & 1) {            /* a tmpfs file (its pages counted: shmem) */
                int fd = open(f, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                for (int k = 0; fd >= 0 && k < (int)(rnd() % 6); k++)
                    if (write(fd, m, MB) < 0)
                        break;
                if (fd >= 0)
                    close(fd);
            }
            if (rnd() & 1) {            /* a child of its own sharing it (copy-on-write) */
                pid_t cc = fork();
                if (cc == 0) {
                    for (size_t i = 0; i < n; i += 2 * PG)
                        m[i]++;
                    _exit(0);
                }
                if (cc > 0)
                    waitpid(cc, 0, 0);
            }
            munmap(m, n);
            _exit(0);
        }
        if (c > 0)
            waitpid(c, 0, 0);
        if (rnd() % 4 == 0)
            unlink(f);
    }
    unlink(f);
}

static void run(int swap, int seconds)
{
    printf("memcgstresstest: (%s swap, %d s)\n", swap ? "with zram" : "no", seconds);
    if (swap) {
        static uint8_t h[PG];
        uint32_t version = 1, last = 16 * MB / PG - 1;
        memcpy(h + 1024, &version, 4);
        memcpy(h + 1028, &last, 4);
        memcpy(h + PG - 10, "SWAPSPACE2", 10);
        int z = put("/sys/block/zram0/disksize", "16M") == 0 ? open("/dev/zram0", O_RDWR) : -1;
        int ok = z >= 0 && pwrite(z, h, PG, 0) == (ssize_t)PG && fsync(z) == 0;
        if (z >= 0)
            close(z);
        check("swap on zram0 (16 MiB)", ok && swapon("/dev/zram0", 0) == 0);
    }
    mkdir("/tmp/mcgfs", 0755);
    check("a tmpfs", mount("tmpfs", "/tmp/mcgfs", "tmpfs", 0, "size=64m") == 0);
    mkdir(CG, 0755);
    check("cgroup2", mount("cgroup2", CG, "cgroup2", 0, 0) == 0);
    put(CG "/cgroup.subtree_control", "+memory");
    mkdir(CG "/top", 0755);
    check("top: 20 MiB", put(CG "/top/memory.max", "20M") == 0);
    put(CG "/top/cgroup.subtree_control", "+memory");
    char dir[GROUPS + 1][64];
    for (int g = 0; g <= GROUPS; g++) {
        snprintf(dir[g], sizeof dir[g], CG "/top/g%d", g);
        if (g < GROUPS) {
            mkdir(dir[g], 0755);
            char p[96];
            snprintf(p, sizeof p, "%s/memory.max", dir[g]);
            put(p, "8M");
            if (swap) {
                snprintf(p, sizeof p, "%s/memory.swap.max", dir[g]);
                put(p, "6M");
            }
        }
    }
    /* the keeper, outside: 16 MiB checked all along */
    int kp[2];
    if (pipe(kp) < 0)
        return;
    pid_t keeper = fork();
    if (keeper == 0) {
        close(kp[0]);
        size_t n = 16 * MB;
        uint32_t *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (size_t i = 0; i < n / 4; i++)
            m[i] = (uint32_t)(i * 2654435761u);
        long bad = 0;
        time_t end = time(0) + seconds;
        while (time(0) < end)
            for (size_t i = 0; i < n / 4; i += 1024)
                bad += m[i] != (uint32_t)(i * 2654435761u);
        for (size_t i = 0; i < n / 4; i++)
            bad += m[i] != (uint32_t)(i * 2654435761u);
        _exit(write(kp[1], &bad, sizeof bad) == sizeof bad ? 0 : 1);
    }
    close(kp[1]);
    time_t end = time(0) + seconds;
    pid_t hogs[GROUPS][HOGS];
    for (int g = 0; g < GROUPS; g++)
        for (int h = 0; h < HOGS; h++) {
            hogs[g][h] = fork();
            if (hogs[g][h] == 0) {
                join(dir[g], getpid());
                hog(g, h, end);
                _exit(0);
            }
        }
    /* meanwhile: oom.group on and off, hogs moved, g3 made and removed */
    rs = 12345;
    long moves = 0, made = 0;
    while (time(0) < end) {
        int g = (int)(rnd() % GROUPS);
        char p[96];
        snprintf(p, sizeof p, "%s/memory.oom.group", dir[g]);
        put(p, rnd() & 1 ? "1" : "0");
        int h = (int)(rnd() % HOGS), to = (int)(rnd() % GROUPS);
        if (hogs[g][h] > 0 && kill(hogs[g][h], 0) == 0) {
            join(dir[to], hogs[g][h]);
            moves++;
        }
        if (mkdir(dir[GROUPS], 0755) == 0) {
            snprintf(p, sizeof p, "%s/memory.max", dir[GROUPS]);
            put(p, "4M");
            pid_t s = fork();
            if (s == 0) {
                join(dir[GROUPS], getpid());
                size_t n = 12 * MB;
                uint8_t *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                for (size_t i = 0; m != MAP_FAILED && i < n; i += PG)
                    m[i] = 1;
                _exit(0);
            }
            if (s > 0)
                waitpid(s, 0, 0);
            snprintf(p, sizeof p, "%s/memory.current", dir[GROUPS]);
            long cur = get(p, 0);
            if (cur != 0)
                printf("memcgstresstest: (g3 at %ld bytes with nobody in it)\n", cur);
            made += rmdir(dir[GROUPS]) == 0 && cur == 0;
        }
        usleep(20000);
    }
    /* a hog killed by the OOM killer (oom.group) ends early: fine; the rest end at the time */
    int killed = 0;
    for (int g = 0; g < GROUPS; g++)
        for (int h = 0; h < HOGS; h++) {
            int st = 0;
            if (hogs[g][h] > 0 && waitpid(hogs[g][h], &st, 0) > 0 && WIFSIGNALED(st))
                killed++;
        }
    long bad = -1;
    int kst = 0;
    check("the keeper read back", read(kp[0], &bad, sizeof bad) == sizeof bad);
    waitpid(keeper, &kst, 0);
    /* the children of hogs killed while waiting for them: orphans, ours
       (a subreaper), still running maybe; all gone before the counts */
    for (int t = 0; t < 200; t++) {
        while (waitpid(-1, 0, WNOHANG) > 0)
            ;
        int busy = 0;
        for (int g = 0; g < GROUPS; g++) {
            char p[320], b[64];
            snprintf(p, sizeof p, "%s/cgroup.procs", dir[g]);
            int fd = open(p, O_RDONLY);
            busy += fd >= 0 && read(fd, b, sizeof b) > 0;
            if (fd >= 0)
                close(fd);
        }
        if (!busy)
            break;
        usleep(50000);
    }
    printf("memcgstresstest: (%ld moves, g3 made and removed clean %ld times, %d hogs killed by a group kill)\n",
           moves, made, killed);
    check("the keeper, outside, never killed", WIFEXITED(kst) && WEXITSTATUS(kst) == 0);
    check("the keeper's pages as written all along", bad == 0);
    check("g3 made, used past its limit and removed clean every time", made > 10);
    long kills = get(CG "/top/memory.events", "oom_kill");
    printf("memcgstresstest: (top's memory.events: oom %ld, oom_kill %ld, oom_group_kill %ld, max %ld)\n",
           get(CG "/top/memory.events", "oom"), kills, get(CG "/top/memory.events", "oom_group_kill"),
           get(CG "/top/memory.events", "max"));
    check("the OOM killer ran, many times", kills > 20);
    for (int g = 0; g < GROUPS; g++)    /* (all first: a hog moved counts its file where it is now) */
        for (int h = 0; h < HOGS; h++) {
            char f[64];
            snprintf(f, sizeof f, "/tmp/mcgfs/g%dh%d", g, h);
            unlink(f);
        }
    for (int g = 0; g < GROUPS; g++) {
        char p[96];
        snprintf(p, sizeof p, "%s/memory.current", dir[g]);
        long cur = get(p, 0), first = cur, topc = get(CG "/top/memory.current", 0);
        int waited = 0;
        for (; cur != 0 && waited < 100; waited++) {    /* (pages let go a moment later: shown) */
            usleep(50000);
            cur = get(p, 0);
        }
        if (first != 0)
            printf("memcgstresstest: (g%d: %ld bytes at first, top %ld then; %ld after %d ms)\n", g, first, topc, cur,
                   waited * 50);
        snprintf(p, sizeof p, "%s/memory.swap.current", dir[g]);
        long sw = swap ? get(p, 0) : 0;
        snprintf(p, sizeof p, "g%d: memory.current 0 (%ld), memory.swap.current 0 (%ld), removed", g, cur, sw);
        check(p, cur == 0 && sw == 0 && rmdir(dir[g]) == 0);
    }
    long tc = get(CG "/top/memory.current", 0);
    char p[96];
    snprintf(p, sizeof p, "top: memory.current 0 (%ld), removed", tc);
    check(p, tc == 0 && rmdir(CG "/top") == 0);
    put(CG "/cgroup.subtree_control", "-memory");
    umount(CG);
    umount("/tmp/mcgfs");
    if (swap) {
        check("swapoff zram0", swapoff("/dev/zram0") == 0);
        put("/sys/block/zram0/reset", "1");
    }
}

int main(void)
{
    int seconds = getenv("DURATION") ? atoi(getenv("DURATION")) : 45;
    setvbuf(stdout, 0, _IONBF, 0);
    prctl(PR_SET_CHILD_SUBREAPER, 1);
    mkdir("/sys", 0755);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    run(0, seconds);
    run(1, seconds);
    printf("memcgstresstest: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}

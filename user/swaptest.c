/* Rainyday: swap on zram (ticket 0216). /dev/zram0 sized by sysfs, given
   Linux's swap header (as mkswap writes it), swapon. Then:
   - a cgroup's memory.max well below what its process writes: no kill, its
     pages go out (/proc/swaps' Used, meminfo's SwapFree, memory.events'
     oom 0) and every one comes back as written (compressible text, pages
     of zeros, of one word, and incompressible ones);
   - a fork over pages that are out: both read them, the child's writes
     stay its own;
   - mremap moves pages that are out; munmap lets go of them (Used falls);
   - mlock'd pages stay in (mincore) while the rest goes;
   - a core dump has the pages that are out as written, a region wholly
     out too;
   - swapoff brings everything back (Used 0, the data as it was); the
     device reset. Bad calls refused: swapon twice (EBUSY), a device with no
     header (EINVAL), as a user (EPERM);
   - pages in use mostly stay in while others are written and go;
   - a disk (a loop device) behind a small zram: zram fills first, then the
     disk; zswap's pool written out to it (its pages there, as written), no
     kill; swapoff reads them back;
   - a swap file on ext2, zswap off (everything written out at once): not
     writable meanwhile (ETXTBSY); a file with holes, or on tmpfs, refused;
   - a cgroup's memory.swap.current, peak and events, and memory.swap.max
     (0: its pages stay in, so it is killed); /proc/PID/status' VmSwap;
     pagemap's bit 62 for pages that are out.
   As root. Prints "swaptest: ok". */
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <linux/loop.h>
#include <sys/resource.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <unistd.h>

#define CG "/tmp/swcg"
#define MB (1UL << 20)
#define PG 4096UL
/* (the ports' tests run on emulated CPUs: a quarter of everything) */
#ifdef __x86_64__
#define PART 1
#else
#define PART 4
#endif
#define HALF (PART == 1 ? 1 : 2)        /* (the disk tests': all of it must pass the pool in RAM) */
#define COLD (PART == 1 ? 32UL : 16UL)   /* MiB */

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("swaptest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1, e = errno;
    close(fd);
    errno = e;
    return r;
}

/* the number after key in a file ("key:" or "key "), or the first number; -1 */
static long get(const char *path, const char *key)
{
    char line[256];
    long v = -1;
    FILE *f = fopen(path, "r");
    size_t n = key ? strlen(key) : 0;
    while (f && v < 0 && fgets(line, sizeof line, f))
        if (!key)
            v = atol(line);
        else if (!strncmp(line, key, n) && (line[n] == ' ' || line[n] == ':'))
            v = atol(line + n + 1);
    if (f)
        fclose(f);
    return v;
}

/* /proc/swaps' Used of dev, in kB; -1: not listed */
static long swap_used_of(const char *dev)
{
    char line[256];
    long v = -1;
    FILE *f = fopen("/proc/swaps", "r");
    while (f && fgets(line, sizeof line, f)) {
        char name[128], type[32];
        long size, used;
        int prio;
        if (sscanf(line, "%127s %31s %ld %ld %d", name, type, &size, &used, &prio) == 5 &&
            !strcmp(name, dev))
            v = used;
    }
    if (f)
        fclose(f);
    return v;
}

static long swap_used_kb(void)
{
    return swap_used_of("/dev/zram0");
}

/* page i's contents by kind: text (compresses), zeros, one word, noise */
static void fill(uint8_t *p, unsigned long i, unsigned seed)
{
    switch (i % 8) {
    case 3:
        memset(p, 0, PG);
        break;
    case 5:
        for (unsigned k = 0; k < PG / 8; k++)
            ((uint64_t *)p)[k] = 0x0101010101010101ull * (i & 0xFF) + seed;
        break;
    case 7: {
        uint32_t x = (uint32_t)(i * 2654435761u) ^ seed;
        for (unsigned k = 0; k < PG / 4; k++) {
            x ^= x << 13, x ^= x >> 17, x ^= x << 5;
            ((uint32_t *)p)[k] = x;
        }
        break;
    }
    default:
        memset(p, 0, PG);               /* (each line shorter than its 64 bytes) */
        for (unsigned k = 0; k < PG; k += 64)
            snprintf((char *)p + k, 64, "page %lu seed %u line %u of the swap test, padded......", i, seed, k / 64);
    }
}

static int same(const uint8_t *p, unsigned long i, unsigned seed)
{
    static uint8_t want[PG];
    fill(want, i, seed);
    return !memcmp(p, want, PG);
}

static int said;

static unsigned long count_bad(uint8_t *m, unsigned long pages, unsigned seed)
{
    unsigned long b = 0;
    for (unsigned long i = 0; i < pages; i++)
        if (!same(m + i * PG, i, seed)) {
            if (!b && said++ < 3) {      /* (the first bad page: where and how) */
                static uint8_t want[PG];
                fill(want, i, seed);
                unsigned k = 0;
                while (k < PG && m[i * PG + k] == want[k])
                    k++;
                unsigned z = 0;
                for (unsigned j = 0; j < PG; j++)
                    z += m[i * PG + j] == 0;
                printf("swaptest: FAIL page %lu (kind %lu) differs at %u: %02x %02x %02x %02x, wanted %02x %02x %02x %02x; %u zero bytes\n",
                       i, i % 8, k, m[i * PG + k], m[i * PG + k + 1], m[i * PG + k + 2], m[i * PG + k + 3],
                       want[k], want[k + 1], want[k + 2], want[k + 3], z);
            }
            b++;
        }
    return b;
}

static int write_header(const char *dev, unsigned long pages)
{
    static uint8_t h[PG];
    memset(h, 0, sizeof h);
    uint32_t version = 1, last = (uint32_t)(pages - 1);
    memcpy(h + 1024, &version, 4);
    memcpy(h + 1028, &last, 4);
    memcpy(h + PG - 10, "SWAPSPACE2", 10);
    int fd = open(dev, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, h, PG) == (ssize_t)PG && fsync(fd) == 0 ? 0 : -1;
    close(fd);
    return r;
}

/* page i at va, seed, wrong or missing in the core file fd: 1 */
static int core_bad(int fd, const uint8_t *va, unsigned long i, unsigned seed)
{
    static uint8_t b[PG];
    ElfW(Ehdr) h;
    ElfW(Phdr) p;
    if (pread(fd, &h, sizeof h, 0) != sizeof h || memcmp(h.e_ident, ELFMAG, SELFMAG))
        return 1;
    for (int k = 0; k < h.e_phnum; k++)
        if (pread(fd, &p, sizeof p, (off_t)(h.e_phoff + (unsigned)k * sizeof p)) == sizeof p && p.p_type == PT_LOAD &&
            (uintptr_t)va >= p.p_vaddr && (uintptr_t)va < p.p_vaddr + p.p_filesz)
            return pread(fd, b, PG, (off_t)(p.p_offset + ((uintptr_t)va - p.p_vaddr))) != (ssize_t)PG || !same(b, i, seed);
    return 1;
}

/* a process with most of its memory out dumps core */
static void core(void)
{
    char was[256] = "", dir[] = "/tmp/swcoreXXXXXX";
    unsigned long n = 24 * MB / PG;
    int fd = open("/proc/sys/kernel/core_pattern", O_RDONLY), st;
    if (fd < 0)
        return;                         /* (a kernel without core dumps) */
    if (read(fd, was, sizeof was - 1) < 0)
        was[0] = 0;
    close(fd);
    check("a directory", mkdtemp(dir) && chdir(dir) == 0);
    put("/proc/sys/kernel/core_pattern", "core");
    put("/proc/sys/kernel/core_uses_pid", "0");
    mkdir(CG "/c", 0755);
    put(CG "/c/memory.max", "8M");
    /* a region of one page, alone, and a large one: the child's are at the same places */
    uint8_t *m = mmap(0, (n + 3) * PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint8_t *one = m + PG, *all = m + 3 * PG;
    pid_t c = fork();
    if (c == 0) {
        char me[16];
        struct rlimit r = { RLIM_INFINITY, RLIM_INFINITY };
        setrlimit(RLIMIT_CORE, &r);
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/c/cgroup.procs", me);
        mprotect(one, PG, PROT_READ | PROT_WRITE);
        mprotect(all, n * PG, PROT_READ | PROT_WRITE);
        fill(one, 0, 7);
        for (unsigned long i = 0; i < n; i++)
            fill(all + i * PG, i, 6);
        unsigned char in = 1;
        mincore(one, PG, &in);
        long out = swap_used_kb();
        put(CG "/cgroup.procs", me);    /* (the core file is not its cgroup's to pay for) */
        if (out < 12 * 1024 || (in & 1))
            _exit(1);
        kill(getpid(), SIGABRT);        /* (pxx's abort() exits with 134) */
    }
    waitpid(c, &st, 0);
    check("pages out, the lone one too", !WIFEXITED(st));
    check("a core", WIFSIGNALED(st) && WCOREDUMP(st));
    fd = open("core", O_RDONLY);
    unsigned long wrong = 0;
    for (unsigned long i = 0; i < n; i++)
        wrong += (unsigned long)core_bad(fd, all + i * PG, i, 6);
    if (wrong)
        printf("swaptest: %lu of %lu pages wrong in the core\n", wrong, n);
    check("its pages as written", wrong == 0);
    check("the lone page there", core_bad(fd, one, 0, 7) == 0);
    close(fd);
    munmap(m, (n + 3) * PG);
    unlink("core");
    put("/proc/sys/kernel/core_pattern", was);
    if (chdir("/") == 0)
        rmdir(dir);
    rmdir(CG "/c");
    check("the core's process let go of all", swap_used_kb() == 0);
}

static long vmstat(const char *key)
{
    return get("/proc/vmstat", key);
}

/* a process in cgroup d (memory.max limit_mb) writes mb MiB; its pages
   read back; some written out to the disk (vmstat's zswpwb); swapoff of
   each of names; read back again */
static void disk_run(const char *tag, const char *const *names, int nn, unsigned limit_mb, unsigned mb)
{
    unsigned long sp = mb * MB / PG;
    long w0 = vmstat("zswpwb");
    char lim[16];
    snprintf(lim, sizeof lim, "%uM", limit_mb);
    mkdir(CG "/d", 0755);
    put(CG "/d/memory.max", lim);
    int q[2], q2[2];
    pipe(q);
    pipe(q2);
    pid_t c = fork();
    if (c == 0) {
        char me[16], x;
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/d/cgroup.procs", me);
        uint8_t *m = mmap(0, sp * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < sp; i++)
            fill(m + i * PG, i, 11);
        char r1 = count_bad(m, sp, 11) ? 'b' : 'g';
        put(CG "/cgroup.procs", me);    /* (out of the limit: swapoff brings all back) */
        write(q[1], &r1, 1);
        read(q2[0], &x, 1);
        _exit(count_bad(m, sp, 11) ? 1 : 0);
    }
    char r1 = 0, msg[128];
    read(q[0], &r1, 1);
    long used[4] = { 0 }, tot = 0;
    for (int k = 0; k < nn; k++)
        tot += used[k] = swap_used_of(names[k]);
    long w1 = vmstat("zswpwb");
    printf("swaptest: %s: used", tag);
    for (int k = 0; k < nn; k++)
        printf(" %s %ld kB", names[k], used[k]);
    printf("; %ld pages written to the disk; zswpout %ld zswpin %ld\n", w1 - w0, vmstat("zswpout"), vmstat("zswpin"));
    snprintf(msg, sizeof msg, "%s: its pages back as written", tag);
    check(msg, r1 == 'g');
    snprintf(msg, sizeof msg, "%s: pages out (past the limit)", tag);
    check(msg, tot > (long)(mb - limit_mb) * 1024 * 3 / 4);
    for (int k = 0; k < nn; k++) {
        snprintf(msg, sizeof msg, "%s: %s used", tag, names[k]);
        check(msg, used[k] > 1024);
    }
    snprintf(msg, sizeof msg, "%s: written out to the disk", tag);
    check(msg, w1 - w0 > 512);
    snprintf(msg, sizeof msg, "%s: no kill", tag);
    check(msg, get(CG "/d/memory.events", "oom_kill") == 0);
    for (int k = nn - 1; k >= 0; k--) {
        snprintf(msg, sizeof msg, "%s: swapoff %s", tag, names[k]);
        check(msg, swapoff(names[k]) == 0);
    }
    write(q2[1], "1", 1);
    int st;
    waitpid(c, &st, 0);
    snprintf(msg, sizeof msg, "%s: as written after swapoff", tag);
    check(msg, WIFEXITED(st) && WEXITSTATUS(st) == 0);
    rmdir(CG "/d");
}

static int loop_attach(const char *file, char *dev, size_t n)
{
    int ctl = open("/dev/loop-control", O_RDWR);
    int k = ctl >= 0 ? ioctl(ctl, LOOP_CTL_GET_FREE) : -1;
    if (ctl >= 0)
        close(ctl);
    if (k < 0)
        return -1;
    snprintf(dev, n, "/dev/loop%d", k);
    int fd = open(dev, O_RDWR), b = open(file, O_RDWR);
    int r = fd >= 0 && b >= 0 ? ioctl(fd, LOOP_SET_FD, b) : -1;
    if (b >= 0)
        close(b);
    return r < 0 ? -1 : fd;
}

#define ZS "/sys/module/zswap/parameters/"

/* a file of mb MiB of zeros, written (no holes): 0 */
static int zero_file(const char *path, unsigned mb)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return -1;
    static uint8_t z[MB];
    int r = 0;
    for (unsigned i = 0; i < mb && !r; i++)
        if (write(fd, z, MB) != (ssize_t)MB) {
            printf("swaptest: (%s: a write at %u MiB: errno %d)\n", path, i, errno);
            r = -1;
        }
    if (!r && (r = fsync(fd)) < 0)
        printf("swaptest: (%s: fsync: errno %d)\n", path, errno);
    close(fd);
    return r;
}

static void disk_tests(void)
{
    mkdir("/tmp/swt", 0755);
    check("a tmpfs", mount("tmpfs", "/tmp/swt", "tmpfs", 0, "size=400m") == 0);
    check("zswap's parameters", get(ZS "max_pool_percent", 0) == 20 && get(ZS "accept_threshold_percent", 0) == 90);
    /* a disk behind a small zram */
    check("a disk's file", zero_file("/tmp/swt/disk", 96 / HALF) == 0);
    char dev[32];
    int lfd = loop_attach("/tmp/swt/disk", dev, sizeof dev);
    check("a loop device", lfd >= 0);
    check("its header", write_header(dev, 96 * MB / HALF / PG) == 0);
    check("a small zram", put("/sys/block/zram0/disksize", PART == 1 ? "16M" : "8M") == 0 &&
                          write_header("/dev/zram0", 16 * MB / HALF / PG) == 0);
    check("swapon zram (100)", swapon("/dev/zram0", SWAP_FLAG_PREFER | 100) == 0);
    check("swapon the disk (10)", swapon(dev, SWAP_FLAG_PREFER | 10) == 0);
    check("swapon the disk twice: EBUSY", swapon(dev, 0) < 0 && errno == EBUSY);
    check("max_pool_percent 1", put(ZS "max_pool_percent", "1") == 0);
    check("accept_threshold_percent", put(ZS "accept_threshold_percent", PART == 1 ? "90" : "10") == 0);
    if (lfd >= 0)                       /* (as Linux: held, it goes once swapoff lets go of it) */
        check("the disk told to go while swap", ioctl(lfd, LOOP_CLR_FD, 0) == 0);
    const char *both[2] = { "/dev/zram0", dev };
    disk_run("zram then disk", both, 2, 24 / HALF, 96 / HALF);
    put(ZS "max_pool_percent", "20");
    put(ZS "accept_threshold_percent", "90");
    struct loop_info64 li;
    check("zram reset", put("/sys/block/zram0/reset", "1") == 0);
    if (lfd >= 0) {
        close(lfd);
        lfd = open(dev, O_RDWR);
        check("the disk gone after", ioctl(lfd, LOOP_GET_STATUS64, &li) < 0 && errno == ENXIO);
        close(lfd);
    }
    unlink("/tmp/swt/disk");

    /* a file on ext2 */
    check("tmpfs file refused", zero_file("/tmp/swt/tmpf", 4) == 0 &&
                                write_header("/tmp/swt/tmpf", 4 * MB / PG) == 0 &&
                                swapon("/tmp/swt/tmpf", 0) < 0 && errno == EINVAL);
    unlink("/tmp/swt/tmpf");
    /* a file on ext2: the image units.sh made with mke2fs on the host (none
       here), its swapfile 40 MiB of 'Z's (written: no holes) */
    if (access("/swe.img", F_OK) < 0) {
        printf("swaptest: (no /swe.img: mke2fs not on the host; the swap file not tried)\n");
        umount("/tmp/swt");
        return;
    }
    char edev[32];
    int efd = loop_attach("/swe.img", edev, sizeof edev);
    mkdir("/tmp/swe", 0755);
    check("the ext2 mounted", efd >= 0 && mount(edev, "/tmp/swe", "ext2", 0, 0) == 0);
    check("its header", write_header("/tmp/swe/swapfile", 40 * MB / PG) == 0);
    int h = open("/tmp/swe/holes", O_RDWR | O_CREAT, 0600);
    check("a file with holes", h >= 0 && ftruncate(h, 8 * MB) == 0);
    close(h);
    check("its header", write_header("/tmp/swe/holes", 8 * MB / PG) == 0);
    check("holes refused", swapon("/tmp/swe/holes", 0) < 0 && errno == EINVAL);
    check("zswap off", put(ZS "enabled", "N") == 0);
    check("swapon the file", swapon("/tmp/swe/swapfile", 0) == 0);
    int w = open("/tmp/swe/swapfile", O_WRONLY);
    check("not writable while swap (ETXTBSY)", w < 0 && errno == ETXTBSY);
    if (w >= 0)
        close(w);
    check("a file in /proc/swaps", swap_used_of("/tmp/swe/swapfile") == 0);
    const char *one[1] = { "/tmp/swe/swapfile" };
    check("umount under a swap file: EBUSY", umount("/tmp/swe") < 0 && errno == EBUSY);
    disk_run("a file", one, 1, 16 / HALF, 44 / HALF);
    put(ZS "enabled", "Y");
    w = open("/tmp/swe/swapfile", O_WRONLY);
    check("writable after swapoff", w >= 0);
    if (w >= 0)
        close(w);
    /* a lazy umount under a swap file: the filesystem goes from sight, the
       file stays swap (its loop device, set to clear itself, kept till
       swapoff), and swapoff takes /proc/swaps' name */
    struct loop_info64 li2;
    memset(&li2, 0, sizeof li2);
    check("the loop device clears itself", efd >= 0 && ioctl(efd, LOOP_GET_STATUS64, &li2) == 0 &&
          (li2.lo_flags |= LO_FLAGS_AUTOCLEAR, ioctl(efd, LOOP_SET_STATUS64, &li2) == 0));
    if (efd >= 0)
        close(efd);
    put(ZS "enabled", "N");
    check("swapon the file again", swapon("/tmp/swe/swapfile", 0) == 0);
    check("lazy umount under it", umount2("/tmp/swe", MNT_DETACH) == 0);
    check("its name gone", access("/tmp/swe/swapfile", F_OK) < 0);
    char bf[96];
    snprintf(bf, sizeof bf, "/sys/block/%s/loop/backing_file", edev + 5);
    check("the loop device kept", get(bf, 0) != -1);
    disk_run("a file lazily unmounted", one, 1, 16 / HALF, 44 / HALF);
    put(ZS "enabled", "Y");
    check("the loop device gone after swapoff", get(bf, 0) == -1);   /* (unbound: its read ENOENT) */
    umount("/tmp/swt");
}

/* memory.swap.*, VmSwap, pagemap (zram on) */
static void cg_swap(void)
{
    unsigned long sp = 32 * MB / PG / PART;
    mkdir(CG "/f", 0755);
    put(CG "/f/memory.max", PART == 1 ? "16M" : "4M");
    check("memory.swap.max there", get(CG "/f/memory.swap.current", 0) == 0);
    int q[2], q2[2];
    pipe(q);
    pipe(q2);
    pid_t c = fork();
    if (c == 0) {
        char me[16], x;
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/f/cgroup.procs", me);
        uint8_t *m = mmap(0, sp * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < sp; i++)
            fill(m + i * PG, i, 13);
        /* its pagemap: pages out have bit 62 (and a slot: root sees it), not 63 */
        long out = 0, both = 0, offs = 0;
        int pm = open("/proc/self/pagemap", O_RDONLY);
        for (unsigned long i = 0; i < sp; i++) {
            uint64_t w = 0;
            pread(pm, &w, 8, (off_t)((uintptr_t)(m + i * PG) / PG * 8));
            out += (w >> 62) & 1;
            both += (w >> 62 & 1) && (w >> 63 & 1);
            offs += (w >> 62 & 1) && (w >> 5 & ((1ULL << 50) - 1));
        }
        close(pm);
        long vmswap = get("/proc/self/status", "VmSwap");
        long cur = get(CG "/f/memory.swap.current", 0) / 1024;
        long roll = get("/proc/self/smaps_rollup", "Swap");
        char line[160];
        int n = snprintf(line, sizeof line, "%ld %ld %ld %ld %ld %ld\n", out, both, offs, vmswap, cur, roll);
        write(q[1], line, (size_t)n);
        read(q2[0], &x, 1);
        _exit(0);
    }
    char line[160] = "";
    read(q[0], line, sizeof line - 1);
    long out = -1, both = -1, offs = -1, vmswap = -1, cur = -1, roll = -1;
    sscanf(line, "%ld %ld %ld %ld %ld %ld", &out, &both, &offs, &vmswap, &cur, &roll);
    printf("swaptest: smaps_rollup's Swap %ld kB\n", roll);
    check("smaps_rollup: Swap as VmSwap", roll >= 0 && roll >= vmswap - 64 && roll <= vmswap + 64);
    printf("swaptest: pagemap %ld out (%ld present too, %ld with a slot), VmSwap %ld kB, memory.swap.current %ld kB\n",
           out, both, offs, vmswap, cur);
    check("pagemap: pages out have bit 62", out > (long)sp / 4);
    check("pagemap: never 62 and 63 both", both == 0);
    check("pagemap: root sees their slots", offs > out / 2);
    check("VmSwap: those pages", vmswap >= out * 4 - 64 && vmswap <= out * 4 + 1024);
    check("memory.swap.current: the cgroup's", cur >= vmswap - 64 && cur <= vmswap + 1024);
    check("memory.swap.peak", get(CG "/f/memory.swap.peak", 0) / 1024 >= cur);
    write(q2[1], "1", 1);
    int st;
    waitpid(c, &st, 0);
    check("memory.swap.current 0 after", get(CG "/f/memory.swap.current", 0) == 0);
    rmdir(CG "/f");

    /* memory.swap.max 0: nothing of it goes out, so past memory.max it is killed */
    mkdir(CG "/g", 0755);
    put(CG "/g/memory.max", PART == 1 ? "16M" : "4M");
    check("memory.swap.max 0", put(CG "/g/memory.swap.max", "0") == 0);
    c = fork();
    if (c == 0) {
        char me[16];
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/g/cgroup.procs", me);
        uint8_t *m = mmap(0, sp * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < sp; i++)
            fill(m + i * PG, i, 13);
        _exit(0);
    }
    waitpid(c, &st, 0);
    check("memory.swap.max 0: killed", WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
    check("memory.swap.events: max", get(CG "/g/memory.swap.events", "max") > 0);
    check("memory.swap.peak 0", get(CG "/g/memory.swap.peak", 0) == 0);
    rmdir(CG "/g");
}

int main(void)
{
    /* the device */
    mkdir("/sys", 0755);
    if (mount("sysfs", "/sys", "sysfs", 0, 0) < 0 && errno != EBUSY)
        check("sysfs mount", 0);
    check("zram0 there", access("/sys/block/zram0/disksize", F_OK) == 0);
    put("/sys/block/zram0/reset", "1");
    check("comp_algorithm lz4", put("/sys/block/zram0/comp_algorithm", "lz4") == 0);
    check("comp_algorithm zstd refused", put("/sys/block/zram0/comp_algorithm", "zstd") < 0 && errno == EINVAL);
    check("a disksize past 64 bits refused", put("/sys/block/zram0/disksize", "18446744073977987072") < 0 && errno == EINVAL);   /* (2^64 + 256M: wrapped, it was 256M) */
    check("disksize", put("/sys/block/zram0/disksize", "256M") == 0);
    check("disksize twice: EBUSY", put("/sys/block/zram0/disksize", "128M") < 0 && errno == EBUSY);
    check("initstate 1", get("/sys/block/zram0/initstate", 0) == 1);
    check("no header: EINVAL", swapon("/dev/zram0", 0) < 0 && errno == EINVAL);
    check("header", write_header("/dev/zram0", 256 * MB / PG) == 0);
    pid_t u = fork();
    if (u == 0) {
        setuid(1000);
        _exit(swapon("/dev/zram0", 0) < 0 && errno == EPERM ? 0 : 1);
    }
    int st;
    waitpid(u, &st, 0);
    check("swapon as a user: EPERM", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    /* systemd watches /proc/swaps by epoll: EPOLLPRI at a change */
    int sfd = open("/proc/swaps", O_RDONLY), ep = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLPRI }, got;
    check("/proc/swaps in epoll", sfd >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, sfd, &ev) == 0);
    check("no change yet", epoll_wait(ep, &got, 1, 0) == 0);
    check("swapon", swapon("/dev/zram0", SWAP_FLAG_PREFER | 100) == 0);
    check("swapon told (EPOLLPRI)", epoll_wait(ep, &got, 1, 0) == 1 && (got.events & EPOLLPRI));
    close(ep);
    close(sfd);
    check("swapon twice: EBUSY", swapon("/dev/zram0", 0) < 0 && errno == EBUSY);
    check("in /proc/swaps, nothing used", swap_used_kb() == 0);
    check("meminfo's SwapTotal", get("/proc/meminfo", "SwapTotal") == 256 * 1024 - 4);
    check("written to while swap: refused", write_header("/dev/zram0", 16) < 0);

    /* a cgroup with 32 MiB; its process writes 96 MiB */
    mkdir("/sys/fs/cgroup", 0755);
    mkdir(CG, 0755);
    if (mount("cgroup2", CG, "cgroup2", 0, 0) < 0 && errno != EBUSY)
        check("cgroup2 mount", 0);
    check("+memory", put(CG "/cgroup.subtree_control", "+memory") == 0);
    mkdir(CG "/a", 0755);
    check("memory.max", put(CG "/a/memory.max", PART == 1 ? "32M" : "8M") == 0);
    /* pages in use stay: 1 MiB read again after every 16 pages of twice
       what there is room for is written; how often one of its pages had gone out */
    mkdir(CG "/h", 0755);
    put(CG "/h/memory.max", PART == 1 ? "16M" : "8M");
    int hp[2];
    pipe(hp);
    pid_t hc = fork();
    if (hc == 0) {
        char me[16];
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/h/cgroup.procs", me);
        unsigned long hot = MB / PG, cold = COLD * MB / PG, gone = 0;
        uint8_t *m = mmap(0, (hot + cold) * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        unsigned char in[MB / PG];
        for (unsigned long i = 0; i < hot; i++)
            fill(m + i * PG, i, 6);
        for (unsigned long i = 0; i < cold; i++) {
            fill(m + (hot + i) * PG, i & ~7ul, 7);
            if (i % 16)
                continue;
            mincore(m, hot * PG, in);
            for (unsigned long k = 0; k < hot; k++) {
                gone += !(in[k] & 1);
                (void)*(volatile uint8_t *)(m + k * PG);
            }
        }
        write(hp[1], &gone, sizeof gone);
        _exit(count_bad(m, hot, 6) != 0);
    }
    unsigned long gone = ~0ul;
    read(hp[0], &gone, sizeof gone);
    waitpid(hc, &st, 0);
    printf("swaptest: a region in use: %lu pages gone out in %lu looks\n", gone, COLD * 16 * MB / PG);
    check("pages in use mostly stay", gone < COLD * 16 * MB / PG / 10);
    check("its pages as written", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    rmdir(CG "/h");

    unsigned long pages = 96 * MB / PART / PG;
    int pfd[2];
    pipe(pfd);
    pid_t c = fork();
    if (c == 0) {
        char me[16];
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/a/cgroup.procs", me);
        uint8_t *m = mmap(0, pages * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < pages; i++)
            fill(m + i * PG, i, 1);
        long used = swap_used_kb();
        unsigned long b1 = count_bad(m, pages, 1);
        unsigned long b2 = count_bad(m, pages, 1);    /* (read twice: in and out again) */
        /* a fork over it: both see it, the child's writes its own */
        pid_t g = fork();
        if (g == 0) {
            unsigned long gb = count_bad(m, pages, 1);
            for (unsigned long i = 0; i < pages; i += 2)
                fill(m + i * PG, i, 2);
            unsigned long gb2 = 0;
            for (unsigned long i = 0; i < pages; i++)
                gb2 += !same(m + i * PG, i, i % 2 ? 1 : 2);
            _exit(gb || gb2 ? 1 : 0);
        }
        int gs;
        waitpid(g, &gs, 0);
        unsigned long b3 = count_bad(m, pages, 1);
        /* mremap: the region moved whole, out pages with it */
        void *to = mmap(0, pages * PG + PG, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);     /* (a place with room, in 2 GiB too) */
        uint8_t *n = mremap(m, pages * PG, pages * PG + PG, MREMAP_MAYMOVE | MREMAP_FIXED, to);
        unsigned long b4 = n == MAP_FAILED ? pages : count_bad(n, pages, 1);
        long before = swap_used_kb();
        munmap(n, pages * PG + PG);
        long after = swap_used_kb();
        /* mlock: those pages stay in while others go */
        uint8_t *l = mmap(0, 4 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < 4 * MB / PG; i++)
            fill(l + i * PG, i, 3);
        int lr = mlock(l, 4 * MB);
        uint8_t *o = mmap(0, 64 * MB / PART, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < 64 * MB / PART / PG; i++)
            fill(o + i * PG, i, 4);
        unsigned char vec[4 * MB / PG];
        mincore(l, 4 * MB, vec);
        unsigned long out = 0;
        for (unsigned long i = 0; i < sizeof vec; i++)
            out += !(vec[i] & 1);
        unsigned long b5 = count_bad(l, 4 * MB / PG, 3) + count_bad(o, 64 * MB / PART / PG, 4);
        char r[256];
        snprintf(r, sizeof r, "%ld %lu %lu %d %lu %lu %ld %ld %d %lu %lu\n", used, b1, b2,
                 WIFEXITED(gs) ? WEXITSTATUS(gs) : 99, b3, b4, before, after, lr, out, b5);
        write(pfd[1], r, strlen(r));
        _exit(0);
    }
    close(pfd[1]);
    char r[256] = "";
    ssize_t k = read(pfd[0], r, sizeof r - 1);
    r[k > 0 ? k : 0] = 0;
    waitpid(c, &st, 0);
    check("the cgroup's process lived", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    long used = -1, before = -1, after = -1;
    unsigned long b1 = 1, b2 = 1, b3 = 1, b4 = 1, out = 1, b5 = 1;
    int gs = 99, lr = -1;
    sscanf(r, "%ld %lu %lu %d %lu %lu %ld %ld %d %lu %lu", &used, &b1, &b2, &gs, &b3, &b4, &before, &after, &lr,
           &out, &b5);
    printf("swaptest: %s", r);
    check("pages went out (Used past half of it)", used > 48 * 1024 / PART);
    check("all came back as written", b1 == 0);
    check("and again", b2 == 0);
    check("a fork's child read them and wrote its own", gs == 0);
    check("the parent's unchanged after", b3 == 0);
    check("mremap took them along", b4 == 0);
    check("munmap let them go", before > 48 * 1024 / PART && after >= 0 && after < before - 48 * 1024 / PART);
    check("mlock", lr == 0);
    check("mlock'd pages stayed in", out == 0);
    check("the rest came back too", b5 == 0);
    check("no kill in the cgroup", get(CG "/a/memory.events", "oom_kill") == 0);
    check("all let go at exit", swap_used_kb() == 0);
    rmdir(CG "/a");

    core();
    cg_swap();

    /* swapoff: what is out comes back */
    unsigned long sp = 48 * MB / PART / PG;
    mkdir(CG "/b", 0755);
    put(CG "/b/memory.max", PART == 1 ? "16M" : "4M");
    int q[2], q2[2];
    pipe(q);
    pipe(q2);
    pid_t d = fork();
    if (d == 0) {
        char me[16], x;
        snprintf(me, sizeof me, "%d", getpid());
        put(CG "/b/cgroup.procs", me);
        uint8_t *m = mmap(0, sp * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (unsigned long i = 0; i < sp; i++)
            fill(m + i * PG, i, 5);
        put(CG "/cgroup.procs", me);    /* (out of the limit: swapoff may bring all back) */
        write(q[1], "1", 1);
        read(q2[0], &x, 1);
        _exit(count_bad(m, sp, 5) ? 1 : 0);
    }
    char x;
    read(q[0], &x, 1);
    long u2 = swap_used_kb();
    check("pages out before swapoff", u2 > 16 * 1024 / PART);
    check("swapoff", swapoff("/dev/zram0") == 0);
    check("gone from /proc/swaps", swap_used_kb() == -1);
    check("meminfo's SwapTotal 0", get("/proc/meminfo", "SwapTotal") == 0);
    write(q2[1], "1", 1);
    waitpid(d, &st, 0);
    check("its pages as written after swapoff", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    rmdir(CG "/b");
    check("reset", put("/sys/block/zram0/reset", "1") == 0);
    check("initstate 0", get("/sys/block/zram0/initstate", 0) == 0);
    disk_tests();
    put(CG "/cgroup.subtree_control", "-memory");     /* (as it was, for the tests after) */
    umount(CG);
    printf(bad ? "swaptest: FAIL\n" : "swaptest: ok\n");
    return bad;
}

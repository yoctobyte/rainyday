/* Rainyday: the cgroup v2 memory controller (ticket 0208). Listed at the
   root; its files in the children once "+memory" is on; a process's pages
   counted and given back; memory.max: past it that cgroup's process is
   killed (memory.events), one in the cgroup beside it is not; a parent's
   limit holds for what is below; memory.oom.group kills all; a limit put
   below what is used kills at once; tmpfs files counted, a write past the
   limit too, and left to the parent when their cgroup goes; a file on
   ext2 bigger than the limit read through a mapping: its cache is given
   back, nobody killed; memory.reclaim gives cache back (EAGAIN past what
   there is); memory.high keeps a writer near it by taking its cache back,
   nobody killed; memory.low keeps a cgroup's cache when the one beside it
   presses on their parent's limit, and without it the cache goes. Bad
   limits refused. As root, on Linux too (its
   memory.swap.max set to 0 where there is one). Prints "memcgtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CG "/tmp/mcg"
#define T "/tmp/mcgt"
#define MB (1 << 20)

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("memcgtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static int put(const char *cg, const char *file, const char *text)
{
    char p[256];
    snprintf(p, sizeof p, CG "/%s/%s", cg, file);
    int fd = open(p, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1, e = errno;
    close(fd);
    errno = e;
    return r;
}

/* the number in a file, or behind key in it; -1: none */
static long get(const char *cg, const char *file, const char *key)
{
    char p[256], line[128];
    long v = -1;
    snprintf(p, sizeof p, CG "/%s/%s", cg, file);
    FILE *f = fopen(p, "r");
    size_t n = key ? strlen(key) : 0;
    while (f && v < 0 && fgets(line, sizeof line, f))
        if (!key)
            v = strncmp(line, "max", 3) ? atol(line) : -2;
        else if (!strncmp(line, key, n) && line[n] == ' ')
            v = atol(line + n + 1);
    if (f)
        fclose(f);
    return v;
}

static int make(const char *cg, const char *max)
{
    char p[256];
    snprintf(p, sizeof p, CG "/%s", cg);
    if (mkdir(p, 0755) < 0)
        return -1;
    put(cg, "memory.swap.max", "0");
    return max ? put(cg, "memory.max", max) : 0;
}

static int gone(const char *cg)
{
    char p[256];
    snprintf(p, sizeof p, CG "/%s", cg);
    for (int i = 0; i < 100; i++) {
        if (rmdir(p) == 0)
            return 1;
        usleep(20000);
    }
    return 0;
}

/* a child in cg that touches mb MiB (or writes them to file), says so and waits */
static pid_t user(const char *cg, int mb, const char *file, int *said)
{
    int p[2];
    if (pipe(p) < 0)
        return -1;
    pid_t c = fork();
    if (c == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (put(cg, "cgroup.procs", "0") < 0)
            _exit(9);
        if (file) {
            static char b[MB];
            int fd = open(file, O_RDWR | O_CREAT, 0644);
            for (int i = 0; i < mb; i++)
                if (write(fd, b, MB) != MB)
                    _exit(8);
            close(fd);
        } else {
            char *m = mmap(0, (size_t)mb * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            for (size_t i = 0; i < (size_t)mb * MB; i += 4096)
                m[i] = 1;
        }
        if (write(p[1], "x", 1) != 1)
            _exit(7);
        for (;;)
            pause();
    }
    close(p[1]);
    char b;
    *said = read(p[0], &b, 1) == 1;     /* (0: it died first) */
    close(p[0]);
    return c;
}

static int killed(pid_t c)
{
    int st = 0;
    return waitpid(c, &st, 0) == c && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL;
}

static void end(pid_t c)
{
    kill(c, SIGKILL);
    waitpid(c, 0, 0);
}

/* file read through mappings, a MiB at a time, by a child in cg (ext2's
   page cache holds mapped pages: read(2) goes by the block cache); 0: done */
static int maptouch(const char *cg, const char *file)
{
    pid_t c = fork();
    if (c == 0) {
        if (put(cg, "cgroup.procs", "0") < 0)
            _exit(99);
        int fd = open(file, O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) < 0)
            _exit(98);
        unsigned sum = 0;
        for (off_t o = 0; o < st.st_size; o += MB) {
            unsigned char *m = mmap(0, MB, PROT_READ, MAP_SHARED, fd, o);
            if (m == MAP_FAILED)
                _exit(97);
            for (int k = 0; k < MB && o + k < st.st_size; k += 4096)
                sum += m[k];
            munmap(m, MB);
        }
        _exit(sum == 0);
    }
    int st = 1;
    waitpid(c, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 96;
}

static void on_ext2(void)
{
    if (system("d=" T "/disk; dd if=/dev/zero of=$d bs=1M count=48 2>/dev/null; "
               "mke2fs -F $d >/dev/null 2>&1 && mkdir -p " T "/e && mount -o loop -t ext2 $d " T "/e 2>/dev/null && "
               "dd if=/dev/urandom of=" T "/e/f bs=1M count=32 2>/dev/null")) {
        printf("memcgtest: no ext2 on a loop device here\n");
        return;
    }
    check("mkdir c", make("c", "8M") == 0);
    pid_t c = fork();
    if (c == 0) {
        if (put("c", "cgroup.procs", "0") < 0)
            _exit(9);
        int fd = open(T "/e/f", O_RDONLY);
        unsigned sum = 0;
        for (int i = 0; i < 32; i++) {  /* (a MiB at a time mapped: the rest of the cache nobody's) */
            unsigned char *m = mmap(0, MB, PROT_READ, MAP_SHARED, fd, (off_t)i * MB);
            if (m == MAP_FAILED)
                _exit(8);
            for (int k = 0; k < MB; k += 4096)
                sum += m[k];
            munmap(m, MB);
        }
        _exit(sum == 0);
    }
    int st = 1;
    waitpid(c, &st, 0);
    check("a file of 32 MiB read under a limit of 8", st == 0);
    long f = get("c", "memory.stat", "file");
    check("its cache counted, within the limit", f > MB && f <= 8 * MB && get("c", "memory.peak", 0) <= 8 * MB);
    check("nobody killed for it", get("c", "memory.events", "oom_kill") == 0 && get("c", "memory.events", "max") > 0);

    /* memory.reclaim */
    long f0 = get("c", "memory.stat", "file");
    check("memory.reclaim 1M", put("c", "memory.reclaim", "1M") == 0 && get("c", "memory.stat", "file") <= f0 - MB);
    check("memory.reclaim past what there is: EAGAIN", put("c", "memory.reclaim", "64M") < 0 && errno == EAGAIN);
    check("memory.reclaim not readable", get("c", "memory.reclaim", 0) == -1);
    umount2(T "/e", MNT_DETACH);
    check("rmdir c", gone("c"));
    /* files written, then the disk mounted again: their cache gone, a read in a cgroup fills it there */
    if (system("d=" T "/disk2; dd if=/dev/zero of=$d bs=1M count=64 2>/dev/null; mke2fs -F $d >/dev/null 2>&1 && "
               "mkdir -p " T "/e2 && mount -o loop -t ext2 $d " T "/e2 && "
               "dd if=/dev/urandom of=" T "/e2/h bs=1M count=16 2>/dev/null && "
               "dd if=/dev/urandom of=" T "/e2/k bs=1M count=5 2>/dev/null && "
               "dd if=/dev/urandom of=" T "/e2/o bs=1M count=24 2>/dev/null && sync && umount " T "/e2 && "
               "mount -o loop -t ext2 $d " T "/e2")) {
        printf("memcgtest: FAIL a second ext2, written and mounted again\n");
        bad = 1;
        return;
    }
    /* memory.high: a reader kept near it */
    check("mkdir h", make("h", 0) == 0 && put("h", "memory.high", "4M") == 0 && get("h", "memory.high", 0) == 4 * MB);
    check("high: 16 MiB read", maptouch("h", T "/e2/h") == 0);
    printf("memcgtest: under memory.high 4M: %ld kB, peak %ld kB, %ld high events\n", get("h", "memory.current", 0) / 1024,
           get("h", "memory.peak", 0) / 1024, get("h", "memory.events", "high"));
    check("kept near memory.high", get("h", "memory.current", 0) <= 5 * MB && get("h", "memory.peak", 0) <= 6 * MB &&
                                   get("h", "memory.events", "high") > 0 && get("h", "memory.events", "oom_kill") == 0 &&
                                   get("h", "memory.events", "max") == 0);
    check("memory.high max", put("h", "memory.high", "max") == 0 && get("h", "memory.high", 0) == -2);
    check("rmdir h", gone("h"));

    /* memory.low: the cache of the protected one kept under the parent's limit */
    check("mkdir p", make("p", "12M") == 0 && put("p", "cgroup.subtree_control", "+memory") == 0 &&
                     make("p/keep", 0) == 0 && make("p/other", 0) == 0 && put("p/keep", "memory.low", "8M") == 0 &&
                     get("p/keep", "memory.low", 0) == 8 * MB);
    check("keep reads 5 MiB", maptouch("p/keep", T "/e2/k") == 0);
    long k0 = get("p/keep", "memory.stat", "file");
    check("other reads 24 MiB", maptouch("p/other", T "/e2/o") == 0);
    long k1 = get("p/keep", "memory.stat", "file");
    printf("memcgtest: memory.low 8M: its cache %ld kB, after the other's 24 MiB %ld kB\n", k0 / 1024, k1 / 1024);
    check("memory.low kept the cache", k0 >= 4 * MB && k1 >= k0 - MB / 4 && get("p", "memory.peak", 0) <= 12 * MB &&
                                       get("p", "memory.events", "oom_kill") == 0);
    check("memory.low 0", put("p/keep", "memory.low", "0") == 0);
    put("p/other", "memory.reclaim", "64M");    /* (its cache gone: the next read presses again; EAGAIN is fine) */
    check("other reads 24 MiB again", maptouch("p/other", T "/e2/o") == 0);
    long k2 = get("p/keep", "memory.stat", "file");
    printf("memcgtest: without memory.low: %ld kB\n", k2 / 1024);
    check("without it, the cache goes", k2 < k1 / 2);
    check("memory.min set", put("p/keep", "memory.min", "2M") == 0 && get("p/keep", "memory.min", 0) == 2 * MB);
    umount2(T "/e2", MNT_DETACH);
    check("rmdir p", gone("p/keep") && gone("p/other") && gone("p"));
}

int main(void)
{
    int said, s2;
    mkdir(CG, 0755), mkdir(T, 0755);
    if (mount("none", CG, "cgroup2", 0, 0) < 0 || mount("tmpfs", T, "tmpfs", 0, 0) < 0) {
        printf("memcgtest: no cgroup2 or tmpfs (errno %d)\n", errno);
        return 1;
    }
    check("+memory", put(".", "cgroup.subtree_control", "+memory") == 0);
    check("mkdir", make("a", 0) == 0 && make("b", "16M") == 0);
    check("max by default", get("a", "memory.max", 0) == -2 && get("b", "memory.max", 0) == 16 * MB);
    check("nothing there yet", get("a", "memory.current", 0) == 0);

    /* counted, and given back */
    pid_t c = user("a", 24, 0, &said);
    long cur = get("a", "memory.current", 0);
    check("24 MiB counted", said && cur >= 24 * MB && cur < 32 * MB && get("a", "memory.stat", "anon") >= 24 * MB);
    end(c);
    for (int i = 0; i < 50 && get("a", "memory.current", 0) > 2 * MB; i++)
        usleep(20000);
    check("given back", get("a", "memory.current", 0) <= 2 * MB && get("a", "memory.stat", "anon") <= 2 * MB);
    check("the peak kept", get("a", "memory.peak", 0) >= 24 * MB);

    /* the limit: the one past it, not the one beside */
    c = user("a", 24, 0, &said);
    pid_t d = user("b", 40, 0, &s2);
    check("past 16 MiB: killed", !s2 && killed(d));
    check("counted: oom_kill 1", get("b", "memory.events", "oom_kill") == 1 && get("b", "memory.events", "oom") >= 1);
    check("never past the limit", get("b", "memory.peak", 0) <= 16 * MB && get("b", "memory.peak", 0) > 14 * MB);
    check("the one in a lives", said && waitpid(c, 0, WNOHANG) == 0 && get("a", "memory.events", "oom_kill") == 0);

    /* lowered below what it uses */
    check("memory.max 8M", put("a", "memory.max", "8M") == 0);
    check("lowered: killed", killed(c) && get("a", "memory.events", "oom_kill") == 1);
    check("bad limits", put("a", "memory.max", "lots") < 0 && errno == EINVAL && put("a", "memory.max", "-1") < 0 &&
                        put("a", "memory.max", "5X") < 0 && get("a", "memory.max", 0) == 8 * MB);

    /* the limit above, two below; oom.group */
    check("nested", make("n", "32M") == 0 && put("n", "cgroup.subtree_control", "+memory") == 0 &&
                    make("n/x", 0) == 0 && make("n/y", 0) == 0);
    c = user("n/x", 8, 0, &said);
    d = user("n/y", 40, 0, &s2);
    check("the parent's limit: the bigger one killed", said && !s2 && killed(d) && waitpid(c, 0, WNOHANG) == 0);
    check("seen from the parent", get("n", "memory.events", "oom_kill") == 1 &&
                                  get("n/x", "memory.events", "oom_kill") == 0 && get("n", "memory.current", 0) >= 8 * MB);
    check("oom.group", put("n", "memory.oom.group", "1") == 0 && get("n", "memory.oom.group", 0) == 1);
    d = user("n/y", 40, 0, &s2);
    check("the whole group killed", !s2 && killed(d) && killed(c));
    check("group kill counted", get("n", "memory.events", "oom_group_kill") >= 1);
    check("rmdir nested", gone("n/x") && gone("n/y") && gone("n"));

    /* tmpfs: written, left behind, and past the limit */
    check("mkdir t", make("t", 0) == 0 && put("t", "cgroup.subtree_control", "+memory") == 0 && make("t/f", "16M") == 0);
    c = user("t/f", 10, T "/f1", &said);
    check("a tmpfs file counted", said && get("t/f", "memory.stat", "shmem") >= 10 * MB);
    end(c);
    check("... and still when its writer is gone", get("t/f", "memory.stat", "shmem") >= 10 * MB);
    d = user("t/f", 20, T "/f2", &s2);
    check("a write past the limit: killed", !s2 && killed(d));
    unlink(T "/f2");
    check("rmdir with pages left", gone("t/f"));
    check("the parent has them", get("t", "memory.stat", "shmem") >= 10 * MB);
    unlink(T "/f1");
    for (int i = 0; i < 50 && get("t", "memory.stat", "shmem") > 0; i++)
        usleep(20000);
    check("until the file goes", get("t", "memory.stat", "shmem") == 0 && get("t", "memory.current", 0) < 2 * MB);
    check("rmdir t", gone("t"));

    on_ext2();

    /* off again */
    check("rmdir a, b", gone("a") && gone("b") && mkdir(CG "/z", 0755) == 0);
    check("-memory", put(".", "cgroup.subtree_control", "-memory") == 0 && access(CG "/z/memory.max", F_OK) < 0);
    check("rmdir z", gone("z"));
    umount2(T, MNT_DETACH), umount2(CG, MNT_DETACH);
    if (!bad)
        printf("memcgtest: ok\n");
    return bad;
}

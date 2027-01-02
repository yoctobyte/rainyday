/* soaktest: everything at once, for a long time (tools/soak.sh starts it).
   Processes side by side, each checking every byte it gets back:
   files     on the ext4 disk: cells of 1 KiB written, overwritten, cut off,
             grown (zeros), renamed, deleted, fsynced, dropped from the cache;
             read back by read, pread and mmap
   memory    more than the machine has, so it goes to the swap disk; written,
             dropped, moved (mremap), checked by forked children too
   processes fork, exec, pipes, signals, exit codes, sixteen at a time
   tcp       over lo, both ways at once, odd sizes
   threads   a mutex, a condition and a ring between four threads
   A worker that gets no further for STALL seconds is named, with what the
   kernel says about it. Seconds: soak=N on the kernel's command line or the
   first argument (60). The ext4 disk and the swap disk are found by their
   labels; without them (or with SOAKDIR=DIR, also on a Linux host) the files
   are there or in /tmp, and there is no swap. Seed: soakseed=N. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define STALL 180
#define MAXW 32

struct slot {
    volatile uint32_t beat;             /* rounds done */
    volatile uint32_t step;             /* the source line it was at last */
    volatile int bad;
};
static struct shared {
    volatile int stop;
    struct slot w[MAXW];
} *sh;
static struct slot *me;
static const char *name = "main";
static char dir[256] = "/tmp/soak";
static uint64_t rs;

static uint32_t rnd(uint32_t n)         /* below n (xorshift64*) */
{
    rs ^= rs >> 12, rs ^= rs << 25, rs ^= rs >> 27;
    return (uint32_t)((rs * 0x2545F4914F6CDD1DULL) >> 32) % n;
}

static __attribute__((noreturn, format(printf, 1, 2))) void die(const char *f, ...)
{
    char b[400];
    int e = errno;
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    printf("soaktest: FAIL %s (round %u, errno %d): %s\n", name, me ? me->beat : 0, e, b);
    fflush(stdout);
    if (me)
        me->bad = 1;
    _exit(1);
}
#define NEED(c, ...) do { if (me) me->step = __LINE__; if (!(c)) die(__VA_ARGS__); } while (0)

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* what the word i of a block is, by the block's key; key 0: zeros */
static uint32_t word(uint64_t key, uint32_t i)
{
    if (!key)
        return 0;
    uint64_t x = key * 0x9E3779B97F4A7C15ULL + i * 0xD6E8FEB86659FD93ULL;
    x ^= x >> 32, x *= 0xD6E8FEB86659FD93ULL;
    return (uint32_t)(x >> 32);
}
static void fill(void *p, size_t n, uint64_t key)
{
    for (uint32_t i = 0; i < n / 4; i++)
        ((uint32_t *)p)[i] = word(key, i);
}
static long differs(const void *p, size_t n, uint64_t key)       /* the first wrong byte's word, or -1 */
{
    for (uint32_t i = 0; i < n / 4; i++)
        if (((const uint32_t *)p)[i] != word(key, i))
            return (long)i * 4;
    return -1;
}

/* ---- files ---- */
#define CELL 1024
#define CELLS 2048                      /* a file: 2 MiB at most */
#define FILES 12
struct file {
    int there, size;                    /* in cells */
    int alt;                            /* which of its two names */
    uint64_t key[CELLS];
};

static void fname(char *b, int id, int i, int alt)
{
    sprintf(b, "%s/w%d/%s%02d", dir, id, alt ? "renamed-" : "f", i);
}

static void check_file(struct file *f, int id, int i, int how)
{
    static uint8_t b[64 * CELL];
    char n[300];
    struct stat st;
    fname(n, id, i, f->alt);
    int fd = open(n, O_RDONLY);
    NEED(fd >= 0, "%s does not open", n);
    NEED(fstat(fd, &st) == 0 && st.st_size == (off_t)f->size * CELL, "%s: %lld bytes, not %lld", n, (long long)st.st_size, (long long)f->size * CELL);
    if (how == 2 && f->size) {
        uint8_t *m = mmap(0, (size_t)f->size * CELL, PROT_READ, MAP_SHARED, fd, 0);
        NEED(m != MAP_FAILED, "mmap of %s", n);
        for (int c = 0; c < f->size; c++) {
            long at = differs(m + (size_t)c * CELL, CELL, f->key[c]);
            NEED(at < 0, "%s by mmap: cell %d of %d wrong at byte %ld", n, c, f->size, at);
        }
        munmap(m, (size_t)f->size * CELL);
    } else {
        for (int c = 0; c < f->size;) {
            int k = 1 + (int)rnd(64);
            if (k > f->size - c)
                k = f->size - c;
            ssize_t want = (ssize_t)k * CELL, r = how ? pread(fd, b, (size_t)want, (off_t)c * CELL) : read(fd, b, (size_t)want);
            NEED(r == want, "%s: read %zd of %zd at cell %d", n, r, want, c);
            for (int j = 0; j < k; j++) {
                long at = differs(b + j * CELL, CELL, f->key[c + j]);
                NEED(at < 0, "%s by %s: cell %d of %d wrong at byte %ld", n, how ? "pread" : "read", c + j, f->size, at);
            }
            c += k;
        }
    }
    close(fd);
}

static void files(int id)
{
    static struct file f[FILES];
    static uint8_t b[64 * CELL];
    char n[300], n2[300];
    sprintf(n, "%s/w%d", dir, id);
    NEED(mkdir(n, 0700) == 0, "mkdir %s", n);
    uint64_t next = ((uint64_t)id << 48) + 1;
    while (!sh->stop) {
        int i = (int)rnd(FILES), what = (int)rnd(20);
        struct file *x = &f[i];
        fname(n, id, i, x->alt);
        if (!x->there || what < 9) {    /* cells written, perhaps past the end (a hole: zeros) */
            int fd = open(n, O_RDWR | (x->there ? 0 : O_CREAT | O_EXCL), 0600);
            NEED(fd >= 0, "%s for writing", n);
            if (!x->there)
                x->there = 1, x->size = 0;
            for (int parts = 1 + (int)rnd(6); parts; parts--) {
                int k = 1 + (int)rnd(64), at = rnd(3) ? (int)rnd((uint32_t)x->size + 1) : (int)rnd(CELLS);
                if (at + k > CELLS)
                    at = CELLS - k;
                for (int j = 0; j < k; j++)
                    fill(b + j * CELL, CELL, next + (uint64_t)j);
                ssize_t r = pwrite(fd, b, (size_t)k * CELL, (off_t)at * CELL);
                NEED(r == (ssize_t)k * CELL, "pwrite of %d cells to %s: %zd", k, n, r);
                for (int j = x->size; j < at; j++)
                    x->key[j] = 0;
                for (int j = 0; j < k; j++)
                    x->key[at + j] = next++;
                if (at + k > x->size)
                    x->size = at + k;
            }
            if (!rnd(6))
                NEED(fsync(fd) == 0, "fsync of %s", n);
            if (!rnd(4))
                posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
            close(fd);
        } else if (what < 11) {         /* cut off, or grown by zeros */
            int to = (int)rnd(CELLS + 1);
            NEED(truncate(n, (off_t)to * CELL) == 0, "truncate of %s", n);
            for (int j = x->size; j < to; j++)
                x->key[j] = 0;
            x->size = to;
        } else if (what < 12) {
            fname(n2, id, i, !x->alt);
            NEED(rename(n, n2) == 0, "rename of %s", n);
            NEED(access(n, F_OK) == -1, "%s still there after its rename", n);
            x->alt = !x->alt;
        } else if (what < 13) {
            NEED(unlink(n) == 0, "unlink of %s", n);
            x->there = 0;
        } else {
            check_file(x, id, i, (int)rnd(3));
        }
        me->beat++;
    }
    for (int i = 0; i < FILES; i++)
        if (f[i].there)
            check_file(&f[i], id, i, 1);
}

/* ---- memory ---- */
static size_t mempages;                 /* of 4 KiB, each worker */
static void memory(int id)
{
    size_t n = mempages;
    uint64_t *key = calloc(n, sizeof *key), next = ((uint64_t)id << 48) + 1;
    uint8_t *m = mmap(0, n * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    NEED(key && m != MAP_FAILED, "%zu pages", n);
    while (!sh->stop) {
        size_t at = rnd((uint32_t)n), k = 1 + rnd(256);
        int what = (int)rnd(64);
        if (k > n - at)
            k = n - at;
        if (what < 30) {
            for (size_t j = at; j < at + k; j++)
                fill(m + j * 4096, 4096, key[j] = next++);
        } else if (what < 58) {
            for (size_t j = at; j < at + k; j++) {
                long w = differs(m + j * 4096, 4096, key[j]);
                NEED(w < 0, "page %zu of %zu wrong at byte %ld", j, n, w);
            }
        } else if (what < 61) {
            long pg = sysconf(_SC_PAGESIZE) / 4096;
            at -= at % (size_t)pg, k -= k % (size_t)pg;
            NEED(!k || madvise(m + at * 4096, k * 4096, MADV_DONTNEED) == 0, "MADV_DONTNEED");
            memset(key + at, 0, k * sizeof *key);
        } else if (what < 62) {         /* all of it to another address */
            uint8_t *to = mmap(0, n * 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            NEED(to != MAP_FAILED, "room for mremap");
            uint8_t *r = mremap(m, n * 4096, n * 4096, MREMAP_MAYMOVE | MREMAP_FIXED, to);
            NEED(r == to, "mremap");
            m = to;
        } else {                        /* a child's copy: as it was, whatever the parent writes meanwhile */
            pid_t p = fork();
            NEED(p >= 0, "fork");
            if (p == 0) {
                for (size_t j = at; j < at + k; j++)
                    if (differs(m + j * 4096, 4096, key[j]) >= 0)
                        _exit(3);
                for (size_t j = at; j < at + k / 4; j++)
                    fill(m + j * 4096, 4096, 7);
                _exit(0);
            }
            for (size_t j = at; j < at + k / 2; j++)
                fill(m + j * 4096, 4096, key[j] = next++);
            int st = -1;
            NEED(waitpid(p, &st, 0) == p && st == 0, "a child's copy of pages %zu+%zu: status %#x", at, k, st);
        }
        me->beat++;
    }
    for (size_t j = 0; j < n; j++) {
        long w = differs(m + j * 4096, 4096, key[j]);
        NEED(w < 0, "at the end: page %zu of %zu wrong at byte %ld", j, n, w);
    }
}

/* ---- processes ---- */
static int child(int key)               /* (exec'd) standard input to output, each word turned round */
{
    uint32_t b[1024];
    size_t have = 0;
    ssize_t r;
    while ((r = read(0, (char *)b + have, sizeof b - have)) > 0) {
        have += (size_t)r;
        size_t n = have / 4;
        for (size_t i = 0; i < n; i++)
            b[i] = ~b[i];
        for (size_t o = 0; o < n * 4;) {
            ssize_t w = write(1, (char *)b + o, n * 4 - o);
            if (w <= 0)
                return 99;
            o += (size_t)w;
        }
        memmove(b, (char *)b + n * 4, have - n * 4);
        have -= n * 4;
    }
    return key;
}

static void processes(int id)
{
    (void)id;
    while (!sh->stop) {
        struct { pid_t p; int in, out, code, kill; uint64_t key; uint32_t n; } c[16];
        int n = 1 + (int)rnd(16);
        for (int i = 0; i < n; i++) {
            int a[2], b[2];
            NEED(pipe2(a, O_CLOEXEC) == 0 && pipe2(b, O_CLOEXEC) == 0, "pipes");
            c[i].code = (int)rnd(90), c[i].kill = !rnd(5), c[i].key = 1 + rnd(1u << 30), c[i].n = 1 + rnd(4096);
            c[i].p = fork();
            NEED(c[i].p >= 0, "fork");
            if (c[i].p == 0) {
                char k[16];
                sprintf(k, "%d", c[i].code);
                dup2(a[0], 0), dup2(b[1], 1);
                execl("/proc/self/exe", "soaktest", "--child", k, (char *)0);
                dprintf(2, "soaktest: exec: errno %d\n", errno);
                _exit(98);
            }
            close(a[0]), close(b[1]);
            c[i].in = a[1], c[i].out = b[0];
        }
        for (int i = 0; i < n; i++) {
            static uint32_t w[4096], g[4096];
            if (c[i].kill) {
                NEED(kill(c[i].p, SIGKILL) == 0, "kill");
            } else {
                fill(w, c[i].n * 4, c[i].key);
                ssize_t k = write(c[i].in, w, c[i].n * 4);
                if (k != (ssize_t)c[i].n * 4) {     /* (it ended early: how?) */
                    int e = errno, st = -1;
                    waitpid(c[i].p, &st, 0);
                    errno = e;
                    die("write of %u to a child: %zd; its status %#x", c[i].n * 4, k, st);
                }
            }
            close(c[i].in);
            size_t have = 0;
            ssize_t r;
            while (have < sizeof g && (r = read(c[i].out, (char *)g + have, sizeof g - have)) > 0)
                have += (size_t)r;
            close(c[i].out);
            int st = -1;
            NEED(waitpid(c[i].p, &st, 0) == c[i].p, "waitpid");
            if (c[i].kill) {
                NEED(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "a killed child's status %#x", st);
                continue;
            }
            NEED(WIFEXITED(st) && WEXITSTATUS(st) == c[i].code, "a child's status %#x, not exit %d", st, c[i].code);
            NEED(have == c[i].n * 4, "%zu bytes back from a child, not %u", have, c[i].n * 4);
            for (uint32_t j = 0; j < c[i].n; j++)
                NEED(g[j] == (uint32_t)~w[j], "word %u of %u from a child", j, c[i].n);
        }
        me->beat++;
    }
}

/* ---- tcp ---- */
static void stream(int s, uint64_t out, uint64_t in, uint32_t words)     /* both ways at once */
{
    static uint32_t o[16384], g[16384];
    size_t sent = 0, got = 0, all = (size_t)words * 4;
    while (sent < all || got < all) {
        struct timeval tv = { .tv_sec = STALL / 2 };
        fd_set r, w;
        FD_ZERO(&r);
        FD_ZERO(&w);
        if (got < all) FD_SET(s, &r);
        if (sent < all) FD_SET(s, &w);
        NEED(select(s + 1, &r, &w, 0, &tv) > 0, "nothing moves: %zu sent, %zu received of %zu", sent, got, all);
        if (FD_ISSET(s, &w)) {
            size_t k = 1 + rnd(sizeof o - 8), lead = sent % 4;
            if (k > all - sent)
                k = all - sent;
            for (size_t i = 0; i < (lead + k + 3) / 4; i++)
                o[i] = word(out, (uint32_t)(sent / 4 + i));
            ssize_t n = send(s, (char *)o + lead, k, MSG_DONTWAIT | MSG_NOSIGNAL);
            NEED(n > 0 || errno == EAGAIN, "send after %zu of %zu", sent, all);
            sent += n > 0 ? (size_t)n : 0;
        }
        if (FD_ISSET(s, &r)) {
            size_t k = 1 + rnd(sizeof g);
            ssize_t n = recv(s, g, k < all - got ? k : all - got, MSG_DONTWAIT);
            NEED(n > 0 || (n < 0 && errno == EAGAIN), "recv after %zu of %zu: %zd", got, all, n);
            for (ssize_t i = 0; i < n; i++) {
                uint32_t x = word(in, (uint32_t)((got + (size_t)i) / 4));
                NEED(((uint8_t *)g)[i] == ((uint8_t *)&x)[(got + (size_t)i) % 4], "byte %zu of %zu received is wrong", got + (size_t)i, all);
            }
            got += n > 0 ? (size_t)n : 0;
        }
    }
}

static void tcp(int id)
{
    (void)id;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t l = sizeof a;
    int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    NEED(bind(ls, (void *)&a, sizeof a) == 0 && listen(ls, 8) == 0 && getsockname(ls, (void *)&a, &l) == 0, "a listener");
    while (!sh->stop) {
        uint32_t words = 1 + rnd(rnd(8) ? 65536 : 1 << 20);
        uint64_t k1 = 1 + rnd(1u << 30), k2 = 1 + rnd(1u << 30);
        pid_t p = fork();
        NEED(p >= 0, "fork");
        if (p == 0) {
            int s = socket(AF_INET, SOCK_STREAM, 0);
            NEED(connect(s, (void *)&a, sizeof a) == 0, "connect");
            stream(s, k1, k2, words);
            _exit(0);
        }
        rs ^= (uint64_t)p << 20;
        int s = accept(ls, 0, 0), st = -1;
        NEED(s >= 0, "accept");
        stream(s, k2, k1, words);
        char c;
        NEED(recv(s, &c, 1, 0) == 0, "no end after the peer's last byte");
        close(s);
        NEED(waitpid(p, &st, 0) == p && st == 0, "the peer's status %#x", st);
        me->beat++;
    }
}

/* ---- threads ---- */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static uint32_t ring[16], head, tail;
static uint64_t put_sum, got_sum;
static int over;

static void *maker(void *arg)
{
    uint64_t r = (uint64_t)(uintptr_t)arg * 0x9E3779B97F4A7C15ULL | 1;
    for (;;) {
        r ^= r >> 12, r ^= r << 25, r ^= r >> 27;
        pthread_mutex_lock(&mu);
        while (head - tail == 16 && !sh->stop)
            pthread_cond_wait(&cv, &mu);
        if (sh->stop) {
            over++;
            pthread_cond_broadcast(&cv);
            pthread_mutex_unlock(&mu);
            return 0;
        }
        ring[head++ % 16] = (uint32_t)r, put_sum += (uint32_t)r;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);
    }
}
static void *taker(void *arg)
{
    (void)arg;
    for (uint32_t n = 0;; n++) {
        pthread_mutex_lock(&mu);
        while (head == tail && over < 2)
            pthread_cond_wait(&cv, &mu);
        if (head == tail) {
            pthread_mutex_unlock(&mu);
            return 0;
        }
        got_sum += ring[tail++ % 16];
        if (!(tail % 64))
            me->beat++;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);
    }
}
static void threads(int id)
{
    pthread_t t[4];
    for (int i = 0; i < 4; i++)
        NEED(pthread_create(&t[i], 0, i < 2 ? maker : taker, (void *)(uintptr_t)(id * 4 + i + 1)) == 0, "a thread");
    while (!sh->stop) {                 /* (and a maker asleep on a full ring wakes at the end) */
        usleep(200000);
        pthread_mutex_lock(&mu);
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);
    }
    for (int i = 0; i < 4; i++)
        NEED(pthread_join(t[i], 0) == 0, "a join");
    NEED(put_sum == got_sum, "put %llu, got %llu", (unsigned long long)put_sum, (unsigned long long)got_sum);
}

/* ---- the start, the watch and the end ---- */
static const struct kind {
    const char *name;
    void (*run)(int);
    int many;
} kinds[] = { { "files", files, 3 }, { "memory", memory, 3 }, { "processes", processes, 2 }, { "tcp", tcp, 2 }, { "threads", threads, 1 } };

static long boot_arg(const char *key, long def)
{
    static char b[4096];
    int fd = open("/proc/cmdline", O_RDONLY);
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    char *p = strstr(b, key);
    return p ? atol(p + strlen(key)) : def;
}

static int disk(const char *label, int at, char *out)    /* /dev/X with label at byte at */
{
    DIR *d = opendir("/sys/block");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char b[16] = { 0 };
        snprintf(out, 64, "/dev/%.50s", e->d_name);
        int fd = e->d_name[0] == '.' ? -1 : open(out, O_RDONLY);
        if (fd < 0)
            continue;
        int hit = pread(fd, b, strlen(label), at) == (ssize_t)strlen(label) && !strcmp(b, label);
        close(fd);
        if (hit)
            return closedir(d), 1;
    }
    if (d)
        closedir(d);
    return 0;
}

static void tell(pid_t p, const char *file)
{
    char n[64], b[1500];
    sprintf(n, "/proc/%d/%s", (int)p, file);
    int fd = open(n, O_RDONLY);
    ssize_t k = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0)
        close(fd);
    b[k > 0 ? k : 0] = 0;
    printf("soaktest: %s:\n%s\n", n, b);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--child"))
        return child(atoi(argv[2]));
    setvbuf(stdout, 0, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);           /* (an error then, and told) */
    long secs = argc > 1 ? atol(argv[1]) : boot_arg("soak=", 60);
    uint64_t seed = (uint64_t)boot_arg("soakseed=", (long)time(0));
    char ext[64], swp[64];
    int mounted = 0, swap = 0;
    sh = mmap(0, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (getenv("SOAKDIR")) {
        snprintf(dir, sizeof dir, "%s", getenv("SOAKDIR"));
    } else {
        mkdir(dir, 0700);
        mkdir("/sys", 0755);            /* (a busybox without mount) */
        if (access("/sys/block", F_OK))
            mount("sysfs", "/sys", "sysfs", 0, 0);
        if (disk("soakfs", 1024 + 120, ext)) {
            NEED(mount(ext, dir, "ext4", 0, 0) == 0, "mount of %s", ext);
            mounted = 1;
        }
        if (disk("soakswap", 1024 + 28, swp)) {
            NEED(swapon(swp, 0) == 0, "swapon %s", swp);
            swap = 1;
        }
    }
    if (!getuid()) {                    /* lo: down until somebody wants it, as on Linux */
        struct ifreq lo = { .ifr_name = "lo" };
        int ls = socket(AF_INET, SOCK_DGRAM, 0);
        NEED(ioctl(ls, SIOCGIFFLAGS, &lo) == 0, "lo's flags");
        lo.ifr_flags |= IFF_UP;
        NEED(ioctl(ls, SIOCSIFFLAGS, &lo) == 0, "lo up");
        close(ls);
    }
    long want = boot_arg("soakdisks=", 0);      /* (soak.sh's: what it gave) */
    NEED(mounted + swap >= want, "%d disks found, not %ld", mounted + swap, want);
    long long ram = (long long)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE);
    /* with swap the three hold 1.2 times the RAM, without a quarter of it */
    mempages = (size_t)((swap ? ram * 2 / 5 : ram / 12) / 4096);
    if (mempages > (256u << 20) / 4096)
        mempages = (256u << 20) / 4096;
    printf("soaktest: %ld s, seed %llu, files on %s, %s, %lld MiB of RAM, 3 x %zu MiB of memory\n", secs, (unsigned long long)seed,
           mounted ? ext : dir, swap ? swp : "no swap", ram >> 20, mempages * 4096 >> 20);
    pid_t pid[MAXW];
    const char *who[MAXW];
    int n = 0;
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        for (int i = 0; i < kinds[k].many; i++, n++) {
            who[n] = kinds[k].name;
            pid[n] = fork();
            NEED(pid[n] >= 0, "fork");
            if (pid[n] == 0) {
                static char nm[32];
                prctl(PR_SET_PDEATHSIG, SIGKILL);
                snprintf(nm, sizeof nm, "%s-%d", kinds[k].name, n);
                name = nm, me = &sh->w[n];
                rs = (seed + 1) * 0x9E3779B97F4A7C15ULL ^ (uint64_t)(n + 1) * 0xD6E8FEB86659FD93ULL;
                kinds[k].run(n);
                _exit(0);
            }
        }
    double start = now(), moved[MAXW], said = start;
    uint32_t last[MAXW] = { 0 };
    int left = n, bad = 0;
    for (int i = 0; i < n; i++)
        moved[i] = start;
    while (left) {
        int st;
        pid_t p;
        while ((p = waitpid(-1, &st, WNOHANG)) > 0)
            for (int i = 0; i < n; i++)
                if (pid[i] == p) {
                    left--, pid[i] = 0;
                    if (st) {
                        printf("soaktest: FAIL %s-%d ended with status %#x after %.0f s\n", who[i], i, st, now() - start);
                        bad = 1;
                    }
                }
        double t = now();
        if (t - start >= (double)secs || bad)
            sh->stop = 1;
        for (int i = 0; i < n; i++) {
            if (sh->w[i].beat != last[i] || !pid[i])
                last[i] = sh->w[i].beat, moved[i] = t;
            if (t - moved[i] > STALL * (sh->stop ? 3 : 1)) {
                printf("soaktest: FAIL %s-%d stands still for %.0f s: round %u, line %u\n", who[i], i, t - moved[i], last[i], sh->w[i].step);
                tell(pid[i], "status"), tell(pid[i], "wchan"), tell(pid[i], "syscall");
                bad = 1, left = 0;
            }
        }
        if (t - said >= 60 || !left) {
            said = t;
            printf("soaktest: %.0f s:", t - start);
            for (int i = 0; i < n; i++)
                printf(" %s %u", who[i], sh->w[i].beat);
            printf("\n");
        }
        usleep(250000);
    }
    for (int i = 0; i < n; i++) {
        if (pid[i])
            kill(pid[i], SIGKILL);
        else if (!sh->w[i].beat)
            printf("soaktest: FAIL %s-%d did nothing\n", who[i], i), bad = 1;
    }
    if (mounted && umount(dir) != 0)
        printf("soaktest: FAIL umount (errno %d)\n", errno), bad = 1;
    if (swap && !bad && swapoff(swp) != 0)
        printf("soaktest: FAIL swapoff (errno %d)\n", errno), bad = 1;
    printf(bad ? "soaktest: FAILED\n" : "soaktest: ok\n");
    return bad;
}

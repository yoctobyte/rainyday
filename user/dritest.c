/* dritest: a DRM device served by a process (/dev/dri-host, dev/dri.c).
   A forked server registers card0 and answers:
   - DRM_IOCTL_VERSION, Linux's own: its fixed part copied in and out by
     the kernel, the name, date and description written through the
     client's pointers (DRIHOST_ACCESS, only while that call is open);
   - mmap of a buffer: a memfd of the server's, the same pages in both;
   - an event: DRIHOST_READY makes the client's poll show POLLIN, its read
     gets the bytes.
   And refused: DRIHOST_ACCESS once a call is answered; registering as a
   user; a mapping of a descriptor the server does not have. When the
   server dies the client gets ENODEV and POLLHUP; a new server registers
   card0 again (a driver restarted). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <rainyday/drihost.h>

struct drm_version {                    /* Linux's include/uapi/drm/drm.h */
    int version_major, version_minor, version_patchlevel;
    size_t name_len;
    char *name;
    size_t date_len;
    char *date;
    size_t desc_len;
    char *desc;
};
#define DRM_IOCTL_VERSION _IOWR('d', 0x00, struct drm_version)
#define BUFOFF 0x100000UL

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("dritest: FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static int reply(int h, uint64_t id, long result, const void *data, uint32_t size)
{
    char buf[sizeof(struct drihost_reply) + 256];
    struct drihost_reply r = { id, result, size, 0 };
    memcpy(buf, &r, sizeof r);
    if (size)
        memcpy(buf + sizeof r, data, size);
    return (int)write(h, buf, sizeof r + size);
}

static int put(int h, uint64_t id, char *to, size_t len, const char *s)
{
    size_t n = strlen(s) < len ? strlen(s) : len;
    struct drihost_access a = { id, (uint64_t)(uintptr_t)to, (uint64_t)(uintptr_t)s, n, 1, 0 };
    return ioctl(h, DRIHOST_ACCESS, &a);
}

/* serves until its client says goodbye (a release); 0 on a clean run */
static int serve(int ready_fd)
{
    int h = open("/dev/dri-host", O_RDWR);
    if (h < 0 || ioctl(h, DRIHOST_REGISTER, 0) < 0) {
        printf("dritest: FAIL: server: %s\n", strerror(errno));
        return 1;
    }
    int mfd = memfd_create("dritest-bo", 0);
    if (mfd < 0 || ftruncate(mfd, 8192) < 0)
        return 1;
    char *bo = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    memset(bo, 0x5A, 8192);
    strcpy(bo, "from the server");
    if (write(ready_fd, "R", 1) != 1)
        return 1;
    uint64_t stale = 0;
    char buf[4096];
    for (;;) {
        long n = read(h, buf, sizeof buf);
        if (n < (long)sizeof(struct drihost_req))
            return 2;
        struct drihost_req q;
        memcpy(&q, buf, sizeof q);
        switch (q.op) {
        case DRIHOST_OPEN:
            reply(h, q.id, 0, 0, 0);
            break;
        case DRIHOST_IOCTL:
            if (q.cmd == DRM_IOCTL_VERSION && q.size == sizeof(struct drm_version)) {
                struct drm_version v;
                memcpy(&v, buf + sizeof q, sizeof v);
                int ok = put(h, q.id, v.name, v.name_len, "rdtest") == 0 &&
                         put(h, q.id, v.date, v.date_len, "20261122") == 0 &&
                         put(h, q.id, v.desc, v.desc_len, "a test device") == 0;
                v.version_major = 1;
                v.version_minor = 6;
                v.name_len = 6;
                v.date_len = 8;
                v.desc_len = 13;
                stale = q.id;
                reply(h, q.id, ok ? 0 : -EFAULT, &v, sizeof v);
                /* answered: the client's memory is out of reach now */
                char c;
                struct drihost_access a = { q.id, (uint64_t)(uintptr_t)v.name, (uint64_t)(uintptr_t)&c, 1, 0, 0 };
                if (ioctl(h, DRIHOST_ACCESS, &a) != -1 || errno != ENOENT)
                    printf("dritest: FAIL: DRIHOST_ACCESS after the answer\n");
            } else if (q.cmd == 0x6403) {       /* (the test's own: a slow one, given up by its caller) */
                usleep(400000);
                char c;
                struct drihost_access a = { q.id, q.arg, (uint64_t)(uintptr_t)&c, 1, 0, 0 };
                if (ioctl(h, DRIHOST_ACCESS, &a) != -1 || errno != ENOENT)
                    printf("dritest: FAIL: DRIHOST_ACCESS to a client that gave up\n");
                if (reply(h, q.id, 0, 0, 0) < 0)
                    printf("dritest: FAIL: the late answer: %s\n", strerror(errno));
            } else if (q.cmd == 0x6401) {       /* (the test's own: "raise an event") */
                struct drihost_ready rd = { q.client, POLLIN, 0 };
                reply(h, q.id, ioctl(h, DRIHOST_READY, &rd), 0, 0);
            } else {
                reply(h, q.id, -EINVAL, 0, 0);
            }
            break;
        case DRIHOST_MMAP: {
            struct drihost_map m = { DRIHOST_MAP_FILE, mfd, 0, 0, 0 };
            if (q.offset != BUFOFF)
                m.fd = 999;             /* a descriptor it does not have: refused */
            reply(h, q.id, 0, &m, sizeof m);
            break;
        }
        case DRIHOST_READ: {
            struct drihost_ready rd = { q.client, 0, 0 };
            ioctl(h, DRIHOST_READY, &rd);
            reply(h, q.id, 0, "EVENT", 5);
            break;
        }
        case DRIHOST_RELEASE:
            if (strcmp(bo, "client was here") != 0)
                printf("dritest: FAIL: the server does not see the client's write (%.20s)\n", bo);
            (void)stale;
            return 0;
        }
    }
}

static void onalarm(int sig)
{
    (void)sig;
}

int main(void)
{
    int p[2];
    if (pipe(p) < 0)
        return 1;
    pid_t s = fork();
    if (s == 0)
        _exit(serve(p[1]));
    char c;
    if (read(p[0], &c, 1) != 1) {
        printf("dritest: FAIL: no server\n");
        return 1;
    }
    int fd = open("/dev/dri/card0", O_RDWR);
    CHECK(fd >= 0, "open card0: %s", strerror(errno));
    int rfd = open("/dev/dri/renderD128", O_RDWR);
    CHECK(rfd >= 0, "open renderD128: %s", strerror(errno));

    char name[16] = "", date[16] = "", desc[32] = "";
    struct drm_version v = { 0, 0, 0, sizeof name - 1, name, sizeof date - 1, date, sizeof desc - 1, desc };
    CHECK(ioctl(fd, DRM_IOCTL_VERSION, &v) == 0, "DRM_IOCTL_VERSION: %s", strerror(errno));
    CHECK(v.version_major == 1 && v.version_minor == 6 && v.name_len == 6, "the version's fixed part (%d.%d, %zu)",
          v.version_major, v.version_minor, v.name_len);
    CHECK(!strcmp(name, "rdtest") && !strcmp(date, "20261122") && !strcmp(desc, "a test device"),
          "the strings written through the pointers: [%s] [%s] [%s]", name, date, desc);

    char *m = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, BUFOFF);
    CHECK(m != MAP_FAILED, "mmap of the buffer: %s", strerror(errno));
    if (m != MAP_FAILED) {
        CHECK(!strcmp(m, "from the server") && (unsigned char)m[8191] == 0x5A, "the buffer's pages are not the server's");
        strcpy(m, "client was here");
    }
    void *bad = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 2 * BUFOFF);
    CHECK(bad == MAP_FAILED && errno == EBADF, "a mapping of a descriptor the server lacks (%s)", strerror(errno));
    CHECK(mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, BUFOFF) == MAP_FAILED, "a private mapping");

    struct pollfd pf = { fd, POLLIN, 0 };
    CHECK(poll(&pf, 1, 0) == 0, "poll before an event (%x)", pf.revents);
    CHECK(ioctl(fd, 0x6401, 0) == 0, "raising an event");
    pf.revents = 0;
    CHECK(poll(&pf, 1, 1000) == 1 && (pf.revents & POLLIN), "poll: no POLLIN after DRIHOST_READY (%x)", pf.revents);
    char ev[16] = "";
    CHECK(read(fd, ev, sizeof ev) == 5 && !memcmp(ev, "EVENT", 5), "the event read");
    CHECK(ioctl(fd, 0x6402, 0) == -1 && errno == EINVAL, "an ioctl the server refuses");

    /* a call given up (a signal) while the server holds it */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = onalarm;            /* (no SA_RESTART) */
    sigaction(SIGALRM, &sa, 0);
    ualarm(100000, 0);
    int x = 0;
    CHECK(ioctl(fd, 0x6403, &x) == -1 && errno == EINTR, "a call interrupted (%s)", strerror(errno));
    usleep(500000);                     /* (its late answer comes and goes) */
    v.name = name;
    CHECK(ioctl(fd, DRM_IOCTL_VERSION, &v) == 0, "a call after the interrupted one: %s", strerror(errno));

    close(rfd);
    if (m != MAP_FAILED)
        munmap(m, 8192);
    close(fd);                          /* (the server checks the write and ends) */
    int st;
    waitpid(s, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the server ended with %x", st);

    /* a server that dies; then one that registers again */
    if (pipe(p) < 0)
        return 1;
    s = fork();
    if (s == 0)
        _exit(serve(p[1]));
    CHECK(read(p[0], &c, 1) == 1, "the second server (card0 again)");
    fd = open("/dev/dri/card0", O_RDWR);
    CHECK(fd >= 0, "open card0 of the second server: %s", strerror(errno));
    kill(s, SIGKILL);
    waitpid(s, &st, 0);
    v.name = name;
    CHECK(ioctl(fd, DRM_IOCTL_VERSION, &v) == -1 && errno == ENODEV, "an ioctl once the server is gone (%s)", strerror(errno));
    pf.fd = fd;
    pf.revents = 0;
    CHECK(poll(&pf, 1, 0) == 1 && (pf.revents & POLLHUP), "poll once the server is gone (%x)", pf.revents);
    close(fd);
    CHECK(open("/dev/dri/card0", O_RDWR) == -1 && errno == ENXIO, "open with no server (%s)", strerror(errno));

    s = fork();
    if (s == 0) {
        if (setuid(65534) < 0)
            _exit(3);
        int h = open("/dev/dri-host", O_RDWR);
        _exit(h < 0 ? 0 : ioctl(h, DRIHOST_REGISTER, 1) == -1 && errno == EPERM ? 0 : 4);
    }
    waitpid(s, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a user registering a card (%x)", st);

    if (!fails)
        printf("dritest: ok\n");
    return fails != 0;
}

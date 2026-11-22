/* dribuftest: what a DRM server hands its clients besides answers
   (kernel/dev/dribuf.c): a forked server registers card2 and, in the
   client's ioctls,
   - gives it a buffer (a dma-buf of a memfd: the same pages; lseek gives
     its size) and a fence (unsignaled, then signaled by the server; poll,
     SYNC_IOC_FILE_INFO, SYNC_IOC_MERGE);
   - takes the buffer back by the client's fd (DRIHOST_BUFID: its own);
   - pins a client's range as a userptr file (both see the same pages,
     also after the client forks; read-only unless asked).
   And refused: giving the client the server's other files, taking the
   client's others, a userptr outside a call, a fence signaled by a
   server not its own. A server that ends fails its unsignaled fences
   (-ENODEV); its buffers stay mapped. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/sync_file.h>
#include <rainyday/drihost.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("dribuftest: FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

struct arg { int64_t a, b; };
#define CMD(nr) ((3u << 30) | ((uint32_t)sizeof(struct arg) << 16) | ('d' << 8) | (nr))
#define GIVE    CMD(0x40)               /* a: the buffer's fd, b: the fence's */
#define SIGNAL  CMD(0x41)
#define TAKE    CMD(0x42)               /* a: the client's fd of the buffer; result 1: its own */
#define USERPTR CMD(0x43)               /* a: an address (2 pages) */
#define LOOK    CMD(0x44)               /* result: the userptr's page 0 byte 0, page 0 byte 100 */
#define FENCE2  CMD(0x45)               /* a: a second fence, never signaled */

static int reply(int h, uint64_t id, long result, const void *data, uint32_t size)
{
    char b[256];
    struct drihost_reply r = { id, result, size, 0 };
    memcpy(b, &r, sizeof r);
    if (size)
        memcpy(b + sizeof r, data, size);
    return write(h, b, sizeof r + size) == (long)(sizeof r + size) ? 0 : -1;
}

static int serve(int ready)
{
    int h = open("/dev/dri-host", O_RDWR), other = open("/dev/dri-host", O_RDWR);
    if (h < 0 || other < 0 || ioctl(h, DRIHOST_REGISTER, 2) < 0) {
        printf("dribuftest: FAIL: server: %s\n", strerror(errno));
        return 1;
    }
    int mfd = memfd_create("bo", 0);
    if (mfd < 0 || ftruncate(mfd, 8192) < 0)
        return 1;
    char *bo = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    strcpy(bo, "hello");
    struct drihost_dmabuf d = { DRIHOST_MAP_FILE, mfd, 0, 8192 };
    int bfd = ioctl(h, DRIHOST_DMABUF, &d);
    long bid = ioctl(h, DRIHOST_BUFID, bfd);
    int ffd = ioctl(h, DRIHOST_FENCE, 0);
    CHECK(bfd >= 0 && bid > 0 && ffd >= 0, "a buffer and a fence: %d %ld %d (%s)", bfd, bid, ffd, strerror(errno));
    struct drihost_dmabuf big = { DRIHOST_MAP_FILE, mfd, 0, 3 * 4096 };
    CHECK(ioctl(h, DRIHOST_DMABUF, &big) == -1 && errno == EINVAL, "a buffer past its memfd's end");
    struct drihost_signal ss = { ffd, 0 };
    CHECK(ioctl(other, DRIHOST_SIGNAL, &ss) == -1 && errno == EPERM, "a fence signaled by another server");
    struct drihost_userptr early = { 1, 0x10000, 4096, 0, 0 };
    CHECK(ioctl(h, DRIHOST_USERPTR, &early) == -1 && errno == ENOENT, "a userptr outside a call");
    char *up = 0;
    if (write(ready, "R", 1) != 1)
        return 1;
    char buf[1024];
    for (;;) {
        long n = read(h, buf, sizeof buf);
        if (n < (long)sizeof(struct drihost_req))
            return 2;
        struct drihost_req q;
        memcpy(&q, buf, sizeof q);
        if (q.op == DRIHOST_RELEASE)
            break;
        if (q.op != DRIHOST_IOCTL) {
            reply(h, q.id, q.op == DRIHOST_OPEN ? 0 : -EINVAL, 0, 0);
            continue;
        }
        struct arg a;
        memcpy(&a, buf + sizeof q, sizeof a);
        long r = 0;
        if (q.cmd == GIVE) {
            struct drihost_fd g1 = { q.id, bfd, DRIHOST_FD_CLOEXEC }, g2 = { q.id, ffd, 0 }, g3 = { q.id, h, 0 };
            a.a = ioctl(h, DRIHOST_GIVEFD, &g1);
            a.b = ioctl(h, DRIHOST_GIVEFD, &g2);
            CHECK(ioctl(h, DRIHOST_GIVEFD, &g3) == -1 && errno == EINVAL, "the server's dri-host given away");
            g3.fd = mfd;
            CHECK(ioctl(h, DRIHOST_GIVEFD, &g3) == -1 && errno == EINVAL, "the server's memfd given away");
        } else if (q.cmd == SIGNAL) {
            r = ioctl(h, DRIHOST_SIGNAL, &ss);
        } else if (q.cmd == TAKE) {
            struct drihost_fd t = { q.id, (int32_t)a.a, 0 }, t0 = { q.id, 1, 0 };
            int sfd = ioctl(h, DRIHOST_TAKEFD, &t);
            r = sfd >= 0 && ioctl(h, DRIHOST_BUFID, sfd) == bid;
            CHECK(ioctl(h, DRIHOST_TAKEFD, &t0) == -1 && errno == EINVAL, "the client's stdout taken");
            close(sfd);
        } else if (q.cmd == USERPTR) {
            struct drihost_userptr u = { q.id, (uint64_t)a.a, 8192, DRIHOST_USERPTR_WRITE, 0 };
            struct drihost_userptr ro = { q.id, (uint64_t)a.a, 4096, 0, 0 };
            int ufd = ioctl(h, DRIHOST_USERPTR, &u), rfd = ioctl(h, DRIHOST_USERPTR, &ro);
            CHECK(ufd >= 0 && rfd >= 0, "userptr: %s", strerror(errno));
            up = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, ufd, 0);
            CHECK(up != MAP_FAILED && !strcmp(up, "userdata"), "the client's pages, mapped in the server");
            if (up != MAP_FAILED)
                strcpy(up + 4096, "fromsrv");
            CHECK(mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, rfd, 0) == MAP_FAILED,
                  "a read-only userptr mapped writable");
            CHECK(ftruncate(ufd, 4096) == -1 && write(rfd, "x", 1) == -1, "a userptr's file resized or written read-only");
            close(ufd);                 /* (mapped: the pages stay pinned until unmapped) */
            close(rfd);
        } else if (q.cmd == LOOK) {
            r = up && up != MAP_FAILED ? (long)up[0] << 8 | up[100] : -1;
        } else if (q.cmd == FENCE2) {
            int f2 = ioctl(h, DRIHOST_FENCE, 0);
            struct drihost_fd g = { q.id, f2, 0 };
            a.a = ioctl(h, DRIHOST_GIVEFD, &g);
            close(f2);
        } else {
            r = -EINVAL;
        }
        reply(h, q.id, r, &a, sizeof a);
    }
    return fails != 0;
}

static int fence_status(int f, uint32_t *num)
{
    struct sync_file_info in;
    memset(&in, 0, sizeof in);
    if (ioctl(f, SYNC_IOC_FILE_INFO, &in) < 0)
        return -999;
    *num = in.num_fences;
    return in.status;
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
        printf("dribuftest: FAIL: no server\n");
        return 1;
    }
    int fd = open("/dev/dri/card2", O_RDWR);
    CHECK(fd >= 0, "open card2: %s", strerror(errno));
    struct arg a = { 0, 0 };
    CHECK(ioctl(fd, GIVE, &a) == 0 && a.a >= 0 && a.b >= 0, "given a buffer and a fence (%lld %lld)",
          (long long)a.a, (long long)a.b);
    int buf = (int)a.a, fen = (int)a.b;
    CHECK(fcntl(buf, F_GETFD) == FD_CLOEXEC && fcntl(fen, F_GETFD) == 0, "their close-on-exec");
    CHECK(lseek(buf, 0, SEEK_END) == 8192, "the buffer's size");
    char *m = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, buf, 0);
    CHECK(m != MAP_FAILED && !strcmp(m, "hello"), "the buffer mapped");
    CHECK(mmap(0, 4096, PROT_READ, MAP_SHARED, buf, 8192) == MAP_FAILED, "a mapping past the buffer's end");
    CHECK(mmap(0, 4096, PROT_READ, MAP_PRIVATE, buf, 0) == MAP_FAILED, "a private mapping of a buffer");
    uint64_t sync = 0;                  /* DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW */
    sync = 3;
    CHECK(ioctl(buf, _IOW('b', 0, uint64_t), &sync) == 0, "DMA_BUF_IOCTL_SYNC");
    struct pollfd pf = { fen, POLLIN, 0 };
    uint32_t num = 0;
    CHECK(poll(&pf, 1, 0) == 0 && fence_status(fen, &num) == 0 && num == 1, "the fence before it is signaled");
    CHECK(ioctl(fd, SIGNAL, &a) == 0, "signal");
    CHECK(poll(&pf, 1, 1000) == 1 && (pf.revents & POLLIN) && fence_status(fen, &num) == 1, "the fence once signaled");

    a.a = buf;
    CHECK(ioctl(fd, TAKE, &a) == 1, "the buffer taken back: not the server's own");

    char *u = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    strcpy(u, "userdata");
    a.a = (int64_t)(uintptr_t)u;
    CHECK(ioctl(fd, USERPTR, &a) == 0, "userptr");
    CHECK(!strcmp(u + 4096, "fromsrv"), "the server's write in the client's page [%s]", u + 4096);
    u[0] = 'U';
    pid_t k = fork();                   /* the child's pages: copies; the parent's: still the server's too */
    if (k == 0) {
        u[100] = 'C';
        _exit(0);
    }
    int st;
    waitpid(k, &st, 0);
    u[100] = 'P';
    CHECK(ioctl(fd, LOOK, &a) == ('U' << 8 | 'P'), "the userptr after a write and a fork (%x)", (unsigned)ioctl(fd, LOOK, &a));

    CHECK(ioctl(fd, FENCE2, &a) == 0 && a.a >= 0, "a second fence");
    struct sync_merge_data md;
    memset(&md, 0, sizeof md);
    strcpy(md.name, "both");
    md.fd2 = (int)a.a;
    CHECK(ioctl(fen, SYNC_IOC_MERGE, &md) == 0 && md.fence >= 0, "merge: %s", strerror(errno));
    CHECK(fence_status(md.fence, &num) == 0 && num == 2, "the merged fence (one not signaled)");

    close(fd);                          /* (the server ends) */
    waitpid(s, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the server ended with %x", st);
    pf.fd = md.fence;
    pf.revents = 0;
    CHECK(poll(&pf, 1, 1000) == 1 && fence_status(md.fence, &num) == -ENODEV,
          "its unsignaled fence once the server is gone (%d)", fence_status(md.fence, &num));
    CHECK(!strcmp(m, "hello"), "the buffer once the server is gone");
    munmap(m, 8192);
    close(buf);
    if (!fails)
        printf("dribuftest: ok\n");
    return fails != 0;
}

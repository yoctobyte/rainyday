/* dribuftest: what a DRM server hands its clients besides answers
   (kernel/dev/dribuf.c): a forked server registers card2 and, in the
   client's ioctls,
   - gives it a buffer (a dma-buf of a memfd: the same pages; lseek gives
     its size) and a fence (unsignaled, then signaled by the server; poll,
     SYNC_IOC_FILE_INFO, SYNC_IOC_MERGE);
   - takes the buffer back by the client's fd (DRIHOST_BUFID: its own);
   - is told when a buffer's last descriptor closes (DRIHOST_BUFGONE);
   - reserves numbers in the client and fills one with a fence, frees one,
     leaves one (free again once the call is answered);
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
#define BUF2    CMD(0x47)               /* a: a second buffer (the server's own fd closed); result: its id */
#define GONE    CMD(0x48)               /* result: the id DRIHOST_BUFGONE last named */
#define USERRO  CMD(0x49)               /* a: a read-only page; result: the userptr's errno */
#define RESERVE CMD(0x46)               /* a: a number filled with a fence; b: one freed; result: one left */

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
    /* a dma-buf of a file the server may only read: read-only, mprotect
       cannot make it writable (the second audit's C3) */
    int tf = open("/tmp/dribuf-ro", O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (tf < 0 || write(tf, "untouched", 9) != 9 || ftruncate(tf, 4096) < 0)
        return 1;
    close(tf);
    int ro = open("/tmp/dribuf-ro", O_RDONLY);
    struct drihost_dmabuf rd = { DRIHOST_MAP_FILE, ro, 0, 4096 };
    int rb = ioctl(h, DRIHOST_DMABUF, &rd);
    long rbid = rb >= 0 ? ioctl(h, DRIHOST_BUFID, rb) : 0;
    char *rp = rb >= 0 ? mmap(0, 4096, PROT_READ, MAP_SHARED, rb, 0) : MAP_FAILED;
    CHECK(rp != MAP_FAILED && !strncmp(rp, "untouched", 9), "a read-only file's dma-buf, mapped to read (%s)",
          strerror(errno));
    CHECK(mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, rb, 0) == MAP_FAILED, "... not to write");
    CHECK(rp != MAP_FAILED && mprotect(rp, 4096, PROT_READ | PROT_WRITE) == -1 && errno == EACCES,
          "... nor made writable by mprotect");
    if (rp != MAP_FAILED)
        munmap(rp, 4096);
    close(rb);
    close(ro);
    unlink("/tmp/dribuf-ro");
    /* the console is written by the kernel: not into a sealed memfd */
    int sealed = memfd_create("sealed", MFD_ALLOW_SEALING);
    CHECK(sealed >= 0 && ftruncate(sealed, 4096 * 16) == 0 && fcntl(sealed, F_ADD_SEALS, F_SEAL_WRITE) == 0,
          "a sealed memfd (%s)", strerror(errno));
    struct drihost_console sc = { sealed, 64, 64, 256, 32, 0, 0 };
    CHECK(ioctl(h, DRIHOST_CONSOLE, &sc) == -1 && errno == EACCES, "a sealed memfd as the console refused (%s)",
          strerror(errno));
    close(sealed);
    struct drihost_signal ss = { ffd, 0 };
    CHECK(ioctl(other, DRIHOST_SIGNAL, &ss) == -1 && errno == EPERM, "a fence signaled by another server");
    struct drihost_userptr early = { 1, 0x10000, 4096, 0, 0 };
    CHECK(ioctl(h, DRIHOST_USERPTR, &early) == -1 && errno == ENOENT, "a userptr outside a call");
    char *up = 0;
    long gone = 0;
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
        if (q.op == DRIHOST_BUFGONE) {
            if ((long)q.offset != rbid)
                gone = (long)q.offset;  /* (no reply; the read-only one's is not the test's) */
            continue;
        }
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
        } else if (q.cmd == USERRO) {
            struct drihost_userptr ro = { q.id, (uint64_t)a.a, 4096, 0, 0 };
            int rfd = ioctl(h, DRIHOST_USERPTR, &ro);
            r = rfd >= 0 ? 0 : errno;
            if (rfd >= 0)
                close(rfd);
        } else if (q.cmd == LOOK) {
            r = up && up != MAP_FAILED ? (long)up[0] << 8 | up[100] : -1;
        } else if (q.cmd == BUF2) {
            struct drihost_dmabuf d2 = { DRIHOST_MAP_FILE, mfd, 4096, 4096 };
            int b2 = ioctl(h, DRIHOST_DMABUF, &d2);
            struct drihost_fd g = { q.id, b2, 0 };
            r = ioctl(h, DRIHOST_BUFID, b2);
            a.a = ioctl(h, DRIHOST_GIVEFD, &g);
            close(b2);
        } else if (q.cmd == GONE) {
            r = gone;
        } else if (q.cmd == RESERVE) {
            struct drihost_fd rv = { q.id, -1, DRIHOST_FD_CLOEXEC };
            int n1 = ioctl(h, DRIHOST_RESERVEFD, &rv), n2 = ioctl(h, DRIHOST_RESERVEFD, &rv);
            int n3 = ioctl(h, DRIHOST_RESERVEFD, &rv);
            CHECK(n1 >= 0 && n2 >= 0 && n3 >= 0 && n1 != n2 && n2 != n3 && n1 != n3, "reserved %d %d %d", n1, n2, n3);
            int f3 = ioctl(h, DRIHOST_FENCE, 0);
            struct drihost_installfd in = { q.id, f3, n1, { 0, 0 } }, no = { q.id, -1, n2, { 0, 0 } };
            struct drihost_installfd bad = { q.id, f3, 999, { 0, 0 } }, mine = { q.id, mfd, n3, { 0, 0 } };
            CHECK(ioctl(h, DRIHOST_INSTALLFD, &bad) == -1 && errno == EBADF, "a number not reserved filled");
            CHECK(ioctl(h, DRIHOST_INSTALLFD, &mine) == -1 && errno == EINVAL, "the server's memfd installed");
            CHECK(ioctl(h, DRIHOST_INSTALLFD, &in) == 0 && ioctl(h, DRIHOST_INSTALLFD, &no) == 0, "install: %s",
                  strerror(errno));
            CHECK(ioctl(h, DRIHOST_INSTALLFD, &in) == -1 && errno == EBADF, "a number filled twice");
            close(f3);
            a.a = n1, a.b = n2, r = n3;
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

/* two pages at a multiple of 32 KiB: a MIPS whose data cache asks for it takes no other as a userptr */
static char *at_32k(int prot)
{
    char *m = mmap(0, 65536, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return m == MAP_FAILED ? m : (char *)(((uintptr_t)m + 32767) & ~(uintptr_t)32767);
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

    char *u = at_32k(PROT_READ | PROT_WRITE);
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

    /* never a page t may not write: a read-only file's cached page, the zero page */
    static char page[4096] = "readonly";
    int bin = open("/tmp/dribuf-ro", O_RDWR | O_CREAT | O_TRUNC, 0444);
    if (bin >= 0 && write(bin, page, sizeof page) == sizeof page)
        bin = (close(bin), open("/tmp/dribuf-ro", O_RDONLY));
    char *rof = bin >= 0 ? mmap(0, 4096, PROT_READ, MAP_SHARED, bin, 0) : MAP_FAILED;
    char *zro = at_32k(PROT_READ);
    CHECK(rof != MAP_FAILED && zro != MAP_FAILED && !strcmp(rof, "readonly") && !zro[0], "read-only mappings: %s", strerror(errno));
    a.a = (int64_t)(uintptr_t)rof;
    CHECK(ioctl(fd, USERRO, &a) == EFAULT, "a userptr of a read-only file's page");
    a.a = (int64_t)(uintptr_t)zro;
    CHECK(ioctl(fd, USERRO, &a) == EFAULT, "a userptr of the zero page");
    if (bin >= 0)
        close(bin);

    long id2 = ioctl(fd, BUF2, &a);
    CHECK(id2 > 0 && a.a >= 0 && ioctl(fd, GONE, &a) == 0, "a second buffer, still open (%ld)", id2);
    close((int)a.a);
    CHECK(ioctl(fd, GONE, &a) == id2, "the server told its buffer's last descriptor closed");

    long left = ioctl(fd, RESERVE, &a);
    pf.fd = (int)a.a;
    pf.revents = 0;
    CHECK(left >= 0 && fcntl((int)a.a, F_GETFD) == FD_CLOEXEC && poll(&pf, 1, 0) == 0,
          "a reserved number filled with a fence");
    CHECK(fcntl((int)a.b, F_GETFD) == -1 && fcntl((int)left, F_GETFD) == -1, "numbers freed, or left unfilled");
    int lo = dup(0);
    CHECK(lo == (int)(a.b < left ? a.b : left), "the lowest free number again (%d)", lo);
    close(lo);
    close((int)a.a);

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

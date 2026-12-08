/* Rainyday: shared memory between processes, as NOT's display backends use
   it (ticket 0084): one process writes through its MAP_SHARED mapping,
   another reads through its own, and the other way. Cases: a memfd
   inherited over fork, a memfd passed with SCM_RIGHTS, a memfd mapped
   before vs after ftruncate, a file in tmpfs passed over SCM_RIGHTS,
   a big (1 MB) memfd mapped by both before writing; and the reader
   touching a page first (read-only, so it reads zeros), the writer
   writing it after: the reader must then see the write (a read fault on
   a shared mapping must not leave it a private zero page). */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

static int fails;

static void sendfd(int s, int fd)
{
    char c = 'x';
    struct iovec v = { &c, 1 };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    memset(&cm, 0, sizeof cm);
    struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
    struct cmsghdr *m = CMSG_FIRSTHDR(&h);
    m->cmsg_level = SOL_SOCKET;
    m->cmsg_type = SCM_RIGHTS;
    m->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(m), &fd, sizeof fd);
    if (sendmsg(s, &h, 0) != 1)
        perror("sendmsg");
}

static int recvfd(int s)
{
    char c;
    struct iovec v = { &c, 1 };
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
    struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
    int fd = -1;
    if (recvmsg(s, &h, 0) != 1)
        return -1;
    for (struct cmsghdr *m = CMSG_FIRSTHDR(&h); m; m = CMSG_NXTHDR(&h, m))
        if (m->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(m), sizeof fd);
    return fd;
}

/* make: the fd; the parent writes at offset `at` (mapped before the child gets it), the child reads, writes back */
static void one(const char *what, int fd, size_t size, size_t at, int pass)
{
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    volatile uint32_t *p = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        printf("shmsharetest: FAIL %s: mmap\n", what);
        fails++;
        return;
    }
    pid_t c = fork();
    if (c == 0) {
        int f = fd;
        if (pass) {
            close(fd);
            f = recvfd(sv[1]);
        }
        volatile uint32_t *q = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        char go;
        if (read(sv[1], &go, 1) != 1 || q == MAP_FAILED)
            _exit(3);
        uint32_t v = q[at / 4];
        q[at / 4 + 1] = 0xCAFE;
        _exit(v == 0xFF0000 ? 0 : 1);
    }
    if (pass)
        sendfd(sv[0], fd);
    p[at / 4] = 0xFF0000;               /* (after the child mapped it, likely; before it reads, surely) */
    usleep(100000);
    if (write(sv[0], "g", 1) != 1)
        perror("write");
    int st;
    waitpid(c, &st, 0);
    int ok_child = WIFEXITED(st) && WEXITSTATUS(st) == 0, ok_back = p[at / 4 + 1] == 0xCAFE;
    if (ok_child && ok_back)
        printf("shmsharetest: %s\n", what);
    else {
        printf("shmsharetest: FAIL %s: child %s (status %#x), parent %s\n", what, ok_child ? "saw it" : "did not see it", st,
               ok_back ? "saw the child's" : "did not see the child's");
        fails++;
    }
    munmap((void *)p, size);
    close(sv[0]);
    close(sv[1]);
}

/* the reader faults the page first (PROT_READ, MAP_SHARED: zeros), then the writer writes it, then the reader reads again */
static void reader_first(const char *what, int fd, size_t size)
{
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    pid_t c = fork();
    if (c == 0) {
        volatile uint32_t *q = mmap(0, size, PROT_READ, MAP_SHARED, fd, 0);
        char go;
        if (q == MAP_FAILED)
            _exit(3);
        uint32_t before = q[100];
        if (write(sv[1], "r", 1) != 1 || read(sv[1], &go, 1) != 1)
            _exit(4);
        _exit(before == 0 && q[100] == 0xFF0000 ? 0 : 1);
    }
    char r;
    if (read(sv[0], &r, 1) != 1)
        perror("read");
    volatile uint32_t *p = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    p[100] = 0xFF0000;
    if (write(sv[0], "g", 1) != 1)
        perror("write");
    int st;
    waitpid(c, &st, 0);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        printf("shmsharetest: %s\n", what);
    else {
        printf("shmsharetest: FAIL %s: the reader did not see the write (status %#x)\n", what, st);
        fails++;
    }
    munmap((void *)p, size);
    close(sv[0]);
    close(sv[1]);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int fd = memfd_create("a", 0);
    if (ftruncate(fd, 4096) < 0)
        perror("ftruncate");
    one("memfd, inherited over fork", fd, 4096, 64, 0);
    close(fd);
    fd = memfd_create("b", MFD_CLOEXEC);
    if (ftruncate(fd, 4096) < 0)
        perror("ftruncate");
    one("memfd, passed with SCM_RIGHTS", fd, 4096, 64, 1);
    close(fd);
    fd = memfd_create("c", MFD_CLOEXEC);
    if (ftruncate(fd, 200 * 150 * 4) < 0)
        perror("ftruncate");
    one("memfd of 120000 bytes, passed, far page", fd, 200 * 150 * 4, 40 * 800 + 120, 1);
    close(fd);
    fd = memfd_create("d", MFD_CLOEXEC);
    if (ftruncate(fd, 1 << 20) < 0)
        perror("ftruncate");
    one("memfd of 1 MB, passed, last page", fd, 1 << 20, (1 << 20) - 64, 1);
    close(fd);
    fd = open("/tmp/shmshare", O_RDWR | O_CREAT | O_TRUNC, 0600);
    unlink("/tmp/shmshare");
    if (ftruncate(fd, 4096) < 0)
        perror("ftruncate");
    one("tmpfs file, passed with SCM_RIGHTS", fd, 4096, 64, 1);
    close(fd);
    fd = memfd_create("e", MFD_CLOEXEC);
    if (ftruncate(fd, 65536) < 0)
        perror("ftruncate");
    reader_first("memfd: the reader's read fault first, the write after", fd, 65536);
    close(fd);
    fd = open("/tmp/shmshare2", O_RDWR | O_CREAT | O_TRUNC, 0600);
    unlink("/tmp/shmshare2");
    if (ftruncate(fd, 65536) < 0)
        perror("ftruncate");
    reader_first("tmpfs file: the reader's read fault first, the write after", fd, 65536);
    close(fd);
    printf("shmsharetest: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}

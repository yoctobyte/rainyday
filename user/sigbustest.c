/* sigbustest: a file mapping past the file's end (ticket 0070, systemd's
   test-journal-interleaving): touching a page wholly past the end is
   SIGBUS (BUS_ADRERR, the address), shared or private; a file cut short
   under a mapping takes its pages from it (private copies too), so they
   fault so; the kept part keeps its bytes, the last page's tail reads
   zeros; a pread() into such a page is EFAULT, the process lives.
   Passes on Linux. */
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int bad;
static sigjmp_buf jb;
static volatile void *got_addr;
static volatile int got_code;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("sigbustest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static void on_bus(int sig, siginfo_t *si, void *uc)
{
    (void)sig; (void)uc;
    got_addr = si->si_addr;
    got_code = si->si_code;
    siglongjmp(jb, 1);
}

#ifdef __s390x__                        /* (the CPU tells the page only) */
#define SAME(at, p) (((unsigned long)(at) ^ (unsigned long)(p)) < 4096 && !((unsigned long)(at) & 4095))
#else
#define SAME(at, p) ((at) == (void *)(p))
#endif

/* 1: the byte at p read; 0: SIGBUS at p (BUS_ADRERR) */
static int touch(volatile char *p, int write)
{
    got_addr = 0;
    got_code = 0;
    if (sigsetjmp(jb, 1))
        return SAME(got_addr, p) && got_code == BUS_ADRERR ? 0 : -1;
    if (write)
        *p = 'w';
    else
        (void)*p;
    return 1;
}

static int file(long size)
{
    char name[] = "/tmp/sigbusXXXXXX";
    int fd = mkstemp(name);
    unlink(name);
    char buf[3 * 4096];
    memset(buf, 'a', sizeof buf);
    if (fd < 0 || write(fd, buf, size) != size)
        return -1;
    return fd;
}

int main(void)
{
    long pg = sysconf(_SC_PAGESIZE);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_bus;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, 0);

    /* a one-page file mapped two pages: the second is past the end */
    int fd = file(pg);
    char *m = mmap(0, 2 * pg, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("mmap", m != MAP_FAILED);
    check("in the file", touch(m, 0) == 1 && m[0] == 'a');
    check("past the end: SIGBUS", touch(m + pg, 0) == 0);
    check("past the end, written: SIGBUS", touch(m + pg + 5, 1) == 0);
    check("pread() into it: EFAULT", pread(fd, m + pg, 1, 0) == -1 && errno == EFAULT);
    char *q = mmap(0, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check("private, past the end: SIGBUS", touch(q + pg, 0) == 0);
    munmap(q, 2 * pg);
    munmap(m, 2 * pg);
    close(fd);

    /* a file cut short under its mappings */
    fd = file(3 * pg);
    m = mmap(0, 3 * pg, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    q = mmap(0, 3 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    check("all three pages", touch(m, 0) == 1 && touch(m + pg, 0) == 1 && touch(m + 2 * pg, 0) == 1);
    check("private copy made", touch(q + 2 * pg, 1) == 1 && q[2 * pg] == 'w' && touch(q + pg, 0) == 1);
    check("ftruncate", ftruncate(fd, pg + 10) == 0);
    check("kept page", touch(m, 0) == 1 && m[0] == 'a');
    check("last page: its bytes", touch(m + pg + 9, 0) == 1 && m[pg + 9] == 'a');
    check("last page: tail zeros", m[pg + 10] == 0 && m[2 * pg - 1] == 0);
    check("cut page: SIGBUS", touch(m + 2 * pg, 0) == 0);
    check("private copy of a cut page: SIGBUS", touch(q + 2 * pg, 0) == 0);
    check("private, kept: there", touch(q + pg, 0) == 1 && q[pg] == 'a');
    check("cut to nothing", ftruncate(fd, 0) == 0);
    check("header: SIGBUS", touch(m, 0) == 0 && touch(q, 0) == 0);
    check("grown again: zeros", ftruncate(fd, 3 * pg) == 0 && touch(m + 2 * pg, 0) == 1 && m[2 * pg] == 0);
    munmap(m, 3 * pg);
    munmap(q, 3 * pg);
    close(fd);

    printf("sigbustest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}

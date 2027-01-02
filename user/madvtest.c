/* Rainyday: madvise, process_madvise, process_mrelease, mseal; and the
   mappings they act on: shared anonymous memory stays shared across fork,
   PROT_NONE memory cannot be read. Remote process_madvise only as root.
   Prints "madvtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MADV_POPULATE_READ
#define MADV_POPULATE_READ 22
#define MADV_POPULATE_WRITE 23
#endif
#ifndef SYS_mseal
#define SYS_mseal 462
#endif

static int bad;
static const long P = 4096;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("madvtest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static sigjmp_buf jb;
static void segv(int s)
{
    (void)s;
    siglongjmp(jb, 1);
}

/* does reading p fault? */
static int faults(volatile char *p)
{
    if (sigsetjmp(jb, 1) == 0) {
        char c = *p;
        (void)c;
        return 0;
    }
    return 1;
}

static char *anon(long n, int prot)
{
    return mmap(0, n, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

/* the exit status of a child that runs f */
static int in_child(int (*f)(void *), void *arg)
{
    pid_t pid = fork();
    if (pid == 0)
        _exit(f(arg));
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
}

static int reads_zero(void *p) { return *(volatile char *)p == 0 ? 0 : 1; }
static int touch_faults(void *p) { return faults(p) ? 7 : 0; }
static int write_42(void *p) { *(volatile int *)p = 42; return 0; }

int main(void)
{
    signal(SIGSEGV, segv);
    signal(SIGBUS, segv);

    /* the mappings themselves */
    volatile int *sh = mmap(0, P, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    check("shared anon", in_child(write_42, (void *)sh) == 0 && *sh == 42);
    int zfd = open("/dev/zero", O_RDWR);
    volatile int *shz = mmap(0, P, PROT_READ | PROT_WRITE, MAP_SHARED, zfd, 0);
    check("shared /dev/zero", in_child(write_42, (void *)shz) == 0 && *shz == 42);
    close(zfd);
    char *none = anon(P, PROT_NONE);
    check("prot_none", faults(none));
    check("prot_none rw", mprotect(none, P, PROT_READ | PROT_WRITE) == 0 && !faults(none));

    /* the arguments */
    char *a = anon(4 * P, PROT_READ | PROT_WRITE);
    check("unaligned", madvise(a + 1, P, MADV_NORMAL) == -1 && errno == EINVAL);
    check("unknown", madvise(a, P, 77) == -1 && errno == EINVAL);
    check("zero length", madvise(a, 0, MADV_DONTNEED) == 0);
    check("hints", madvise(a, P, MADV_SEQUENTIAL) == 0 && madvise(a, P, MADV_WILLNEED) == 0 &&
                   madvise(a, P, MADV_COLD) == 0 && madvise(a, P, MADV_PAGEOUT) == 0);
    munmap(a + 2 * P, P);
    check("hole", madvise(a, 4 * P, MADV_NORMAL) == -1 && errno == ENOMEM);

    /* DONTNEED: private anonymous memory comes back zeroed, a private
       file mapping comes back as the file, shared memory keeps its data */
    memset(a, 7, P);
    check("dontneed", madvise(a, P, MADV_DONTNEED) == 0 && a[0] == 0 && a[P - 1] == 0);
    memset(a, 7, P);
    check("free", madvise(a, P, MADV_FREE) == 0);
    a[0] = 1;
    check("after free", a[0] == 1);
    char path[64];
    snprintf(path, sizeof path, "/tmp/madv.%d", getpid());
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0600);
    check("file", fd >= 0 && write(fd, "file contents", 13) == 13 && ftruncate(fd, P) == 0);
    char *f = mmap(0, P, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    memcpy(f, "changed", 7);
    check("dontneed file", madvise(f, P, MADV_DONTNEED) == 0 && memcmp(f, "file contents", 13) == 0);
    check("free file", madvise(f, P, MADV_FREE) == -1 && errno == EINVAL);
    check("remove private", madvise(f, P, MADV_REMOVE) == -1 && errno == EACCES &&
                            madvise(a, P, MADV_REMOVE) == -1 && errno == EINVAL);
    *sh = 5;
    check("dontneed shared", madvise((void *)sh, P, MADV_DONTNEED) == 0 && *sh == 5);

    /* populating */
    char *ro = anon(2 * P, PROT_READ);
    check("populate read", madvise(ro, 2 * P, MADV_POPULATE_READ) == 0);
    check("populate write ro", madvise(ro, P, MADV_POPULATE_WRITE) == -1 && errno == EINVAL);
    char *nn = anon(P, PROT_NONE);
    check("populate none", madvise(nn, P, MADV_POPULATE_READ) == -1 && errno == EINVAL);
    char *pw = anon(3 * P, PROT_READ | PROT_WRITE);
    unsigned char vec[3];
    check("populate write", madvise(pw, 3 * P, MADV_POPULATE_WRITE) == 0 &&
                            mincore(pw, 3 * P, vec) == 0 && (vec[0] & vec[1] & vec[2] & 1));

    /* fork: DONTFORK leaves the region out, WIPEONFORK zeroes it */
    char *df = anon(3 * P, PROT_READ | PROT_WRITE);
    memset(df, 9, 3 * P);
    check("dontfork", madvise(df + P, P, MADV_DONTFORK) == 0);
    check("dontfork child", in_child(touch_faults, df + P) == 7 && in_child(touch_faults, df) == 0 &&
                            in_child(touch_faults, df + 2 * P) == 0);
    check("dofork", madvise(df + P, P, MADV_DOFORK) == 0 && in_child(touch_faults, df + P) == 0);
    check("wipeonfork", madvise(df, P, MADV_WIPEONFORK) == 0 && in_child(reads_zero, df) == 0 &&
                        df[0] == 9 && in_child(reads_zero, df + P) == 1);
    check("keeponfork", madvise(df, P, MADV_KEEPONFORK) == 0 && in_child(reads_zero, df) == 1);
    check("wipeonfork shared", madvise((void *)sh, P, MADV_WIPEONFORK) == -1 && errno == EINVAL);
    check("dumps", madvise(df, P, MADV_DONTDUMP) == 0 && madvise(df, P, MADV_DODUMP) == 0);

    /* process_madvise */
    struct iovec iov[2] = { { pw, P }, { pw + 2 * P, P } };
    int self = (int)syscall(SYS_pidfd_open, getpid(), 0);
    pw[0] = 3;
    check("process_madvise self", syscall(SYS_process_madvise, self, iov, 2, MADV_DONTNEED, 0) == 2 * P &&
                                  pw[0] == 0);
    check("process_madvise flags", syscall(SYS_process_madvise, self, iov, 2, MADV_COLD, 1) == -1 &&
                                   errno == EINVAL);
    int pipefd[2];
    if (pipe(pipefd) < 0)
        return 1;
    pid_t kid = fork();
    if (kid == 0) {
        char c;
        if (read(pipefd[0], &c, 1) < 0)
            _exit(1);
        _exit(0);
    }
    int kfd = (int)syscall(SYS_pidfd_open, kid, 0);
    if (getuid() == 0) {
        check("process_madvise remote", syscall(SYS_process_madvise, kfd, iov, 2, MADV_COLD, 0) == 2 * P);
        check("process_madvise remote dontneed",
              syscall(SYS_process_madvise, kfd, iov, 2, MADV_DONTNEED, 0) == -1 && errno == EINVAL);
    }

    /* process_mrelease: only for a process that is dying */
    check("mrelease alive", syscall(SYS_process_mrelease, kfd, 0) == -1 && errno == EINVAL);
    check("mrelease flags", syscall(SYS_process_mrelease, kfd, 1) == -1 && errno == EINVAL);
    kill(kid, SIGKILL);
    check("mrelease dying", syscall(SYS_process_mrelease, kfd, 0) == 0);
    waitpid(kid, 0, 0);
    check("mrelease reaped", syscall(SYS_process_mrelease, kfd, 0) == -1 && errno == ESRCH);

    /* mseal */
    char *s = anon(3 * P, PROT_READ | PROT_WRITE);
    check("mseal flags", syscall(SYS_mseal, s, P, 1) == -1 && errno == EINVAL);
    check("mseal unaligned", syscall(SYS_mseal, s + 1, P, 0) == -1 && errno == EINVAL);
    check("mseal", syscall(SYS_mseal, s + P, P, 0) == 0);
    check("sealed munmap", munmap(s, 3 * P) == -1 && errno == EPERM);
    check("sealed mprotect", mprotect(s + P, P, PROT_READ) == -1 && errno == EPERM);
    check("sealed mremap", mremap(s + P, P, 2 * P, MREMAP_MAYMOVE) == MAP_FAILED && errno == EPERM);
    check("sealed fixed", mmap(s, 2 * P, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) ==
                          MAP_FAILED && errno == EPERM);
    {                                   /* (the old range across the sealed page's split regions:
                                           EPERM, not EFAULT; LTP's mseal01) */
        char *to = anon(8 * P, PROT_READ);
        check("sealed mremap across regions", mremap(s, 3 * P, 2 * P, MREMAP_MAYMOVE | MREMAP_FIXED, to) ==
                                              MAP_FAILED && errno == EPERM);
        munmap(to, 8 * P);
    }
    check("sealed dontneed rw", madvise(s + P, P, MADV_DONTNEED) == 0);
#ifdef SYS_pkey_alloc
    /* protection keys: none to give (pkey_alloc ENOSPC, as Linux without
       PKU; LTP's check then skips), pkey_mprotect with -1 an mprotect: of a
       sealed page EPERM too */
    errno = 0;
    check("pkey_alloc: ENOSPC", syscall(SYS_pkey_alloc, 0, 0) == -1 && errno == ENOSPC);
    errno = 0;
    check("pkey_alloc flags: EINVAL", syscall(SYS_pkey_alloc, 1, 0) == -1 && errno == EINVAL);
    errno = 0;
    check("pkey_free: EINVAL", syscall(SYS_pkey_free, 5) == -1 && errno == EINVAL);
    errno = 0;
    check("pkey_mprotect sealed: EPERM", syscall(SYS_pkey_mprotect, s + P, P, PROT_READ, -1) == -1 && errno == EPERM);
    errno = 0;
    check("pkey_mprotect key 1: EINVAL", syscall(SYS_pkey_mprotect, s + 2 * P, P, PROT_READ, 1) == -1 && errno == EINVAL);
    check("pkey_mprotect -1", syscall(SYS_pkey_mprotect, s + 2 * P, P, PROT_READ | PROT_WRITE, -1) == 0);
#endif
    check("beside the seal", munmap(s, P) == 0 && mprotect(s + 2 * P, P, PROT_READ) == 0);
    char *sr = anon(P, PROT_READ);
    check("seal ro", syscall(SYS_mseal, sr, P, 0) == 0);
    check("sealed dontneed ro", madvise(sr, P, MADV_DONTNEED) == -1 && errno == EPERM);
    check("sealed willneed ro", madvise(sr, P, MADV_WILLNEED) == 0);
    char *h = anon(3 * P, PROT_READ);
    munmap(h + P, P);
    check("mseal hole", syscall(SYS_mseal, h, 3 * P, 0) == -1 && errno == ENOMEM &&
                        munmap(h, P) == 0);

    close(fd);
    unlink(path);
    if (!bad)
        printf("madvtest: ok\n");
    return bad;
}

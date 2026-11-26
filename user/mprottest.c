/* Rainyday: a mapping never gets more than its file allows (ticket 0017).
   mprotect may not add PROT_WRITE to a shared map of a file opened
   read-only (the audit's C1: any user wrote /etc/passwd), nor to a
   sealed memfd's map or a SHM_RDONLY attach, nor PROT_EXEC to a file on a
   noexec mount. A private map may become writable (its writes are its
   own copy) and the file stays as it was. F_SEAL_WRITE is refused (EBUSY)
   while a shared map could still write. /dev/fb0, if there is one: no
   writable map through a read-only descriptor, and mremap does not grow
   it. The root-only parts (a noexec mount) are skipped for a user.
   Prints "mprottest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <setjmp.h>
#include <signal.h>
#include <unistd.h>

#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#define F_SEAL_WRITE 8
#endif

static sigjmp_buf back;
static volatile int faulted;
static void segv(int sig)
{
    (void)sig;
    faulted = 1;
    siglongjmp(back, 1);
}

static int fail(const char *what)
{
    printf("mprottest: FAIL %s (errno %d)\n", what, errno);
    return 1;
}

/* a 4 KiB file with known contents */
static int make(const char *path)
{
    char page[4096];
    memset(page, 'a', sizeof page);
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0 || write(fd, page, sizeof page) != sizeof page)
        return -1;
    return close(fd);
}

static int unchanged(const char *path)
{
    char c = 0;
    int fd = open(path, O_RDONLY);
    int ok = fd >= 0 && pread(fd, &c, 1, 0) == 1 && c == 'a';
    close(fd);
    return ok;
}

int main(void)
{
    char dir[] = "/tmp/mprottest.XXXXXX", path[64];
    if (!mkdtemp(dir))
        return fail("mkdtemp");
    snprintf(path, sizeof path, "%s/f", dir);
    if (make(path) < 0)
        return fail("make the file");

    /* a shared map of a file opened read-only: no PROT_WRITE, ever */
    int fd = open(path, O_RDONLY);
    char *p = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    if (fd < 0 || p == MAP_FAILED)
        return fail("map read-only");
    if (mprotect(p, 4096, PROT_READ | PROT_WRITE) == 0 || errno != EACCES)
        return fail("mprotect RW of a read-only shared map not EACCES");
    if (mprotect(p, 4096, PROT_READ) != 0 || mprotect(p, 4096, PROT_NONE) != 0 ||
        mprotect(p, 4096, PROT_READ) != 0)
        return fail("mprotect within what the file allows");
    if (p[0] != 'a')
        return fail("read through the map");
    munmap(p, 4096);

    /* a private map of the same: writable, and the file stays */
    p = mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED || mprotect(p, 4096, PROT_READ | PROT_WRITE) != 0)
        return fail("mprotect RW of a private map");
    p[0] = 'x';
    munmap(p, 4096);
    close(fd);
    if (!unchanged(path))
        return fail("a private map's write reached the file");

    /* a memfd: sealed, its read-only shared map stays read-only; and the
       seal waits until no shared map could write */
    int m = memfd_create("mprottest", MFD_ALLOW_SEALING);
    if (m < 0 || ftruncate(m, 4096) < 0)
        return fail("memfd");
    char *q = mmap(0, 4096, PROT_READ, MAP_SHARED, m, 0);
    if (q == MAP_FAILED)
        return fail("map the memfd");
    if (fcntl(m, F_ADD_SEALS, F_SEAL_WRITE) == 0 || errno != EBUSY)
        return fail("F_SEAL_WRITE with a shared map that could write not EBUSY");
    munmap(q, 4096);
    if (fcntl(m, F_ADD_SEALS, F_SEAL_WRITE) != 0)
        return fail("F_SEAL_WRITE with no maps");
    q = mmap(0, 4096, PROT_READ, MAP_SHARED, m, 0);
    if (q == MAP_FAILED)
        return fail("map the sealed memfd read-only");
    if (mprotect(q, 4096, PROT_READ | PROT_WRITE) == 0 || errno != EACCES)
        return fail("mprotect RW of a sealed memfd's map not EACCES");
    munmap(q, 4096);
    close(m);

    /* SHM_RDONLY */
    int id = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
    if (id < 0)
        return fail("shmget");
    char *s = shmat(id, 0, SHM_RDONLY);
    if (s == (void *)-1)
        return fail("shmat SHM_RDONLY");
    if (mprotect(s, 4096, PROT_READ | PROT_WRITE) == 0 || errno != EACCES)
        return fail("mprotect RW of a SHM_RDONLY attach not EACCES");
    shmdt(s);
    shmctl(id, IPC_RMID, 0);

    /* noexec: no PROT_EXEC by mprotect either (root: it needs a mount) */
    char nx[80], nxf[96];
    snprintf(nx, sizeof nx, "%s/nx", dir);
    snprintf(nxf, sizeof nxf, "%s/f", nx);
    mkdir(nx, 0755);
    if (mount("tmpfs", nx, "tmpfs", MS_NOEXEC, 0) == 0) {
        if (make(nxf) < 0 || (fd = open(nxf, O_RDONLY)) < 0)
            return fail("noexec file");
        p = mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p == MAP_FAILED)
            return fail("map the noexec file");
        if (mprotect(p, 4096, PROT_READ | PROT_EXEC) == 0 || errno != EACCES)
            return fail("mprotect EXEC of a noexec file's map not EACCES");
        munmap(p, 4096);
        close(fd);
        unlink(nxf);
        umount(nx);
    } else {
        printf("mprottest: (no noexec mount: not root; skipped)\n");
    }
    rmdir(nx);

    /* the framebuffer, if there is one */
    int fb = open("/dev/fb0", O_RDONLY);
    if (fb >= 0) {
        if (mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0) != MAP_FAILED || errno != EACCES)
            return fail("writable map of fb0 through a read-only descriptor not EACCES");
        char *f = mmap(0, 4096, PROT_READ, MAP_SHARED, fb, 0);
        if (f == MAP_FAILED)
            return fail("read-only map of fb0");
        if (mprotect(f, 4096, PROT_READ | PROT_WRITE) == 0 || errno != EACCES)
            return fail("mprotect RW of a read-only fb0 map not EACCES");
        if (mremap(f, 4096, 1 << 20, 0) != MAP_FAILED || mremap(f, 4096, 1 << 20, MREMAP_MAYMOVE) != MAP_FAILED)
            return fail("mremap grew fb0's map");
        munmap(f, 4096);
        close(fb);
    }

    /* PROT_NONE is out of reach however the memory comes: MAP_HUGETLB's
       pages are put in at once (they were user-reachable; ticket 0055).
       (Linux, with no huge pages set aside: ENOMEM, nothing to check.) */
    char *h = mmap(0, 2 << 20, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
    if (h != MAP_FAILED) {              /* (read here: a fork's child might not have the pages) */
        struct sigaction sa = { .sa_handler = segv }, old;
        sigaction(SIGSEGV, &sa, &old);
        faulted = 0;
        if (sigsetjmp(back, 1) == 0) {
            volatile char x = h[4096];
            (void)x;
        }
        sigaction(SIGSEGV, &old, 0);
        if (!faulted)
            return fail("a PROT_NONE MAP_HUGETLB page read");
        munmap(h, 2 << 20);
    }
    /* neither MAP_SHARED nor MAP_PRIVATE: EINVAL (a bad fd: EBADF first) */
    if (mmap(0, 4096, PROT_READ, MAP_ANONYMOUS, -1, 0) != MAP_FAILED || errno != EINVAL)
        return fail("mmap with no type not EINVAL");
    if (mmap(0, 4096, PROT_READ, 0, 999, 0) != MAP_FAILED || errno != EBADF)
        return fail("mmap with no type and a bad fd not EBADF");

    unlink(path);
    rmdir(dir);
    printf("mprottest: ok\n");
    return 0;
}

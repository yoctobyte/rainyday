/* Rainyday: hardening a user sees (ticket 0030).
   - Nothing is mapped below vm.mmap_min_addr (64 KiB) but by CAP_SYS_RAWIO,
     so a kernel null-pointer bug faults rather than reading or running what
     a program put at address 0. As uid 1000: mmap MAP_FIXED,
     MAP_FIXED_NOREPLACE, mremap MREMAP_FIXED and shmat at a low address are
     EPERM; a hint there lands higher. As root MAP_FIXED at 0x1000 works, as
     on Linux.
   - The kernel log (syslog(2), dmesg) is root's (CAP_SYSLOG): it holds
     kernel addresses. As uid 1000 reading it is EPERM (on a Linux host
     this depends on kernel.dmesg_restrict: then not checked).
   Prints "hardentest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("hardentest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static void as_user(void)
{
    void *low = (void *)0x1000;
    errno = 0;
    check("MAP_FIXED low", mmap(low, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED &&
                           errno == EPERM);
    errno = 0;
    check("MAP_FIXED_NOREPLACE low", mmap(low, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED &&
                                     errno == EPERM);
    errno = 0;
    check("MAP_FIXED at 0", mmap(0, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED &&
                            errno == EPERM);
    void *h = mmap(low, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check("a low hint lands higher", h != MAP_FAILED && (unsigned long)h >= 0x10000);
    void *m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    errno = 0;
    check("mremap low", mremap(m, 4096, 4096, MREMAP_MAYMOVE | MREMAP_FIXED, low) == MAP_FAILED && errno == EPERM);
    int id = shmget(IPC_PRIVATE, 4096, 0600);
    if (id >= 0) {
        errno = 0;
        check("shmat low", shmat(id, low, 0) == (void *)-1 && (errno == EPERM || errno == EACCES));
        shmctl(id, IPC_RMID, 0);
    }
    char log[64];
    int restricted = 1, fd = open("/proc/sys/kernel/dmesg_restrict", O_RDONLY);
    if (fd >= 0) {                      /* (a Linux host says; Rainyday always is) */
        char c = '1';
        if (read(fd, &c, 1) == 1)
            restricted = c != '0';
        close(fd);
    }
    if (restricted) {
        errno = 0;
        check("dmesg as a user", syscall(SYS_syslog, 3, log, (int)sizeof log) == -1 && errno == EPERM);
    }
}

int main(void)
{
    if (getuid() == 0) {
        void *p = mmap((void *)0x1000, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        check("root MAP_FIXED low", p == (void *)0x1000);
        if (p != MAP_FAILED)
            munmap(p, 4096);
        pid_t kid = fork();
        if (kid == 0) {
            if (setgid(1000) < 0 || setuid(1000) < 0)
                _exit(2);
            as_user();
            _exit(bad);
        }
        int st;
        waitpid(kid, &st, 0);
        check("as uid 1000", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    } else {
        as_user();
    }
    if (bad)
        return 1;
    printf("hardentest: ok\n");
    return 0;
}

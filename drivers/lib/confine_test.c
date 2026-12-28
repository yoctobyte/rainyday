/* confine_test: a driver process under the real confinement (confine.c,
   ticket 0037) tries what a driver taken over would. Two instances run as
   the same user (as all usbhid instances do as drv-usb): a sibling that
   confines itself and waits, and one that opens the gated device
   (vfio-pci.ids=1b36:0010, as for vfiodev_test), maps BAR 0, confines
   itself with usbhid's list of system calls plus openat and getdents64
   (so that the empty root is what refuses files, not only the filter),
   and then cannot:
     open a file           /etc/passwd, /dev/vfio/vfio: not there (ENOENT);
                           open(2) itself, not on the list: EPERM; the
                           root is empty and read-only
     signal the sibling    kill, tgkill: EPERM (its own threads: yes)
     mremap the BAR        EPERM, the mapping unchanged
     ptrace                PTRACE_ATTACH to the sibling, TRACEME: EPERM;
                           process_vm_readv: EPERM
   and the sibling is still alive after. Run as root; prints
   "confine_test: ok". */
#define _GNU_SOURCE
#include "confine.h"
#include "vfiodev.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYS_open                        /* (the newer 64-bit CPUs' have only openat, ppoll) */
#define SYS_poll  SYS_ppoll
#define SYS_pause SYS_ppoll
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("confine_test: FAIL " __VA_ARGS__); printf(" (errno %d)\n", errno); fails++; } } while (0)

/* usbhid's (drivers/usbhid/usbhid.c), and openat, getdents64 (the empty
   root shown) and pause (the sibling's wait) */
static const int allowed[] = {
    SYS_read, SYS_write, SYS_writev, SYS_close, SYS_lseek, SYS_pread64, SYS_pwrite64, SYS_ioctl, SYS_poll,
    SYS_ppoll, SYS_mmap, SYS_munmap, SYS_mprotect, SYS_madvise, SYS_brk, SYS_futex,
    SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_restart_syscall,
    SYS_nanosleep, SYS_clock_nanosleep, SYS_clock_gettime, SYS_getpid, SYS_gettid, SYS_tgkill,
    SYS_fstat, SYS_newfstatat, SYS_exit, SYS_exit_group,
    SYS_socketpair, SYS_sendmsg, SYS_recvfrom, SYS_recvmsg,
    SYS_openat, SYS_getdents64, SYS_pause,
};
#define NALLOWED ((int)(sizeof allowed / sizeof allowed[0]))

static volatile sig_atomic_t got_usr1;
static void on_usr1(int s) { (void)s; got_usr1 = 1; }

static void sibling(int ready)
{
    if (confine_become("confine_test", "150", allowed, NALLOWED) < 0)
        _exit(2);
    char c = 1;
    if (write(ready, &c, 1) != 1)
        _exit(3);
    for (;;)
        pause();
}

static void attacker(pid_t sib)
{
    const char *why = "";
    struct vfiodev *d = vfiodev_open(0, 0, &why);
    if (!d) {
        printf("confine_test: FAIL no gated device: %s: %s\n", why, strerror(errno));
        exit(1);
    }
    uint64_t size = 0;
    volatile void *bar = vfiodev_bar(d, 0, &size);
    CHECK(bar && size >= 4096, "BAR 0 not mapped");
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, 0);
    if (confine_become("confine_test", "150", allowed, NALLOWED) < 0)
        exit(1);

    /* files */
    errno = 0;
    CHECK(openat(AT_FDCWD, "/etc/passwd", O_RDONLY) < 0 && errno == ENOENT, "/etc/passwd opened");
    errno = 0;
    CHECK(openat(AT_FDCWD, "/dev/vfio/vfio", O_RDWR) < 0 && errno == ENOENT, "/dev/vfio/vfio opened");
    errno = 0;
    CHECK(openat(AT_FDCWD, "../../etc/passwd", O_RDONLY) < 0 && errno == ENOENT, "../../etc/passwd opened");
#ifdef SYS_open
    errno = 0;
    CHECK(syscall(SYS_open, "/etc/passwd", O_RDONLY) < 0 && errno == EPERM, "open(2) allowed");
#endif
    errno = 0;
    CHECK(openat(AT_FDCWD, "/x", O_RDWR | O_CREAT, 0600) < 0, "a file made in the empty root");
    int root = openat(AT_FDCWD, "/", O_RDONLY | O_DIRECTORY);
    CHECK(root >= 0, "the root not opened");
    if (root >= 0) {
        char buf[1024];
        long n = syscall(SYS_getdents64, root, buf, sizeof buf), entries = 0;
        for (long o = 0; o < n; entries++)
            o += *(unsigned short *)(buf + o + 16);
        CHECK(n > 0 && entries == 2, "the root holds %ld entries, not just . and ..", entries);
        close(root);
    }

    /* signals */
    errno = 0;
    CHECK(kill(sib, SIGKILL) < 0 && errno == EPERM, "kill reached the sibling");
    errno = 0;
    CHECK(syscall(SYS_tgkill, sib, sib, SIGKILL) < 0 && errno == EPERM, "tgkill reached the sibling");
    errno = 0;
    CHECK(syscall(SYS_tgkill, getpid(), (pid_t)syscall(SYS_gettid), SIGUSR1) == 0 && got_usr1,
          "tgkill to itself refused");

    /* the BAR: neither grown nor moved (C7) */
    if (bar) {
        errno = 0;
        void *r = mremap((void *)bar, size, size * 2, MREMAP_MAYMOVE);
        CHECK(r == MAP_FAILED && errno == EPERM, "mremap of the BAR allowed");
        errno = 0;
        r = mremap((void *)bar, size, size, MREMAP_MAYMOVE | MREMAP_FIXED, (char *)bar + (64ULL << 20));
        CHECK(r == MAP_FAILED && errno == EPERM, "mremap moved the BAR");
        CHECK(*(volatile uint32_t *)bar != 0xFFFFFFFFu, "the BAR unmapped");
    }

    /* tracing */
    errno = 0;
    CHECK(ptrace(PTRACE_ATTACH, sib, 0, 0) < 0 && errno == EPERM, "PTRACE_ATTACH to the sibling");
    errno = 0;
    CHECK(ptrace(PTRACE_TRACEME, 0, 0, 0) < 0 && errno == EPERM, "PTRACE_TRACEME");
    char x[8];
    struct iovec mine = { x, sizeof x }, theirs = { (void *)0x400000, sizeof x };
    errno = 0;
    CHECK(syscall(SYS_process_vm_readv, sib, &mine, 1, &theirs, 1, 0) < 0 && errno == EPERM, "process_vm_readv");
    /* the filesystems: no mount of its own (a tmpfs over its root, proc to look around) */
    errno = 0;
    CHECK(syscall(SYS_mount, "none", "/", "tmpfs", 0, 0) < 0, "mount allowed");
    errno = 0;
    CHECK(syscall(SYS_mount, "proc", "/", "proc", 0, 0) < 0, "mount of proc allowed");
    exit(fails ? 1 : 0);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    if (geteuid() != 0) {
        printf("confine_test: skipped (not root)\n");
        return 0;
    }
    int p[2];
    if (pipe(p) < 0)
        return 1;
    pid_t sib = fork();
    if (sib == 0) {
        close(p[0]);
        sibling(p[1]);
    }
    close(p[1]);
    char c;
    if (sib < 0 || read(p[0], &c, 1) != 1) {
        printf("confine_test: FAIL the sibling did not confine itself\n");
        return 1;
    }
    pid_t a = fork();
    if (a == 0)
        attacker(sib);
    int st = 0;
    waitpid(a, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        printf("confine_test: FAIL the confined driver (status %#x)\n", st);
        fails++;
    }
    if (waitpid(sib, &st, WNOHANG) != 0) {
        printf("confine_test: FAIL the sibling is gone\n");
        fails++;
    }
    kill(sib, SIGKILL);
    waitpid(sib, &st, 0);
    if (!fails)
        printf("confine_test: ok\n");
    return fails != 0;
}

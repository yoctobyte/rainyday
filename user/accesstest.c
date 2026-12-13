/* Rainyday: who may look into another process (ticket 0026). Started as
   root, it sets up (set-id copies of itself, processes with capabilities)
   and the checks run in children that drop to uid 1000:
     caps      a same-uid process that kept capabilities (KEEPCAPS): no
               PTRACE_ATTACH, no process_vm_readv, no /proc/<pid>/mem;
               one without them: attach works (the control)
     getfd     pidfd_getfd from a set-group-id program run by the same
               user: EPERM (the old check compared its real gid only);
               from the plain program: works
     mem       /proc/self/mem opened before exec'ing a set-user-id root
               program, written by that program: it reaches nothing (the
               mempodipper pattern: bound at open, not checked at use)
     memparent the parent's /proc/<child>/mem across the child's exec of
               the set-user-id program: no write
     pers      ADDR_NO_RANDOMIZE does not survive a set-user-id exec
     pgrp      pidfd_send_signal(PIDFD_SIGNAL_PROCESS_GROUP) into a group
               with a root member: the root one is not signalled
   As a user (also when not started as root, e.g. on a Linux host):
     proc      /proc/1/maps unreadable, /proc/1/{cwd,exe,fd/0,ns/net}
               links unreadable
     ids       a socket's fd link names its st_ino; /proc/net/unix shows
               no kernel address
   Prints "accesstest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/personality.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <grp.h>
#include <unistd.h>

#ifndef PIDFD_SIGNAL_PROCESS_GROUP
#define PIDFD_SIGNAL_PROCESS_GROUP 4
#endif

static char dir[] = "/tmp/accesstest";
static int bad;
static volatile char secret[16] = "untouched";

static void fail(const char *what, long r, int err)
{
    printf("accesstest: FAIL %s (returned %ld, errno %d)\n", what, r, err);
    fflush(stdout);
    bad = 1;
}

static int pidfd_open(pid_t pid)
{
    return (int)syscall(SYS_pidfd_open, pid, 0);
}

/* uid and gid 1000, dumpable again (a set*id call clears it, as Linux) */
static void become_user(void)
{
    if (getuid() == 0 && (setgroups(0, 0) || setresgid(1000, 1000, 1000) || setresuid(1000, 1000, 1000)))
        _exit(90);
    prctl(PR_SET_DUMPABLE, 1);
}

/* a child that tells its parent it is ready (one byte on fd w) and waits */
static void hold(int w)
{
    char c = 1;
    if (write(w, &c, 1) != 1)
        _exit(91);
    for (;;)
        pause();
}

static void wait_ready(int r)
{
    char c;
    if (read(r, &c, 1) != 1)
        fail("child ready", -1, errno);
}

static void reap(pid_t pid)
{
    kill(pid, SIGKILL);
    waitpid(pid, 0, __WALL);
}

/* fork; the child runs fn as uid 1000 and exits with its result */
static int as_user(const char *name, int (*fn)(void))
{
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        become_user();
        _exit(fn());
    }
    int st;
    if (waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        printf("accesstest: FAIL %s: status %#x\n", name, st);
        bad = 1;
        return 1;
    }
    return 0;
}

/* ---- caps ---- */

static pid_t holder(int keepcaps)
{
    int p[2];
    if (pipe(p) < 0)
        return -1;
    pid_t c = fork();
    if (c == 0) {
        if (keepcaps)
            prctl(PR_SET_KEEPCAPS, 1);
        become_user();
        hold(p[1]);
    }
    wait_ready(p[0]);
    close(p[0]);
    close(p[1]);
    return c;
}

static pid_t capped, plain;

static int caps_case(void)
{
    int e = 0;
    long r = ptrace(PTRACE_ATTACH, capped, 0, 0);
    if (r == 0 || errno != EPERM) {
        fail("caps: attach to a same-uid process with capabilities", r, errno);
        e = 1;
    }
    char buf[8];
    struct iovec l = { buf, sizeof buf }, rv = { (void *)&secret, sizeof buf };
    r = process_vm_readv(capped, &l, 1, &rv, 1, 0);
    if (r >= 0 || errno != EPERM) {
        fail("caps: process_vm_readv of it", r, errno);
        e = 1;
    }
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/mem", capped);
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        fail("caps: open its /proc/<pid>/mem", fd, 0);
        close(fd);
        e = 1;
    }
    /* the control: the same without capabilities */
    r = ptrace(PTRACE_ATTACH, plain, 0, 0);
    if (r != 0) {
        fail("caps: attach to a same-uid process without capabilities", r, errno);
        e = 1;
    } else {
        waitpid(plain, 0, __WALL);
        ptrace(PTRACE_DETACH, plain, 0, 0);
    }
    return e;
}

/* ---- getfd ---- */

static int run_held(const char *prog, pid_t *pid)
{
    int p[2];
    if (pipe(p) < 0)
        return -1;
    *pid = fork();
    if (*pid == 0) {
        dup2(p[1], 3);
        execl(prog, prog, "--hold", (char *)0);
        _exit(92);
    }
    close(p[1]);
    wait_ready(p[0]);
    close(p[0]);
    return 0;
}

static int getfd_case(void)
{
    int e = 0;
    char prog[64];
    pid_t pid;
    snprintf(prog, sizeof prog, "%s/sgid", dir);
    if (run_held(prog, &pid) < 0)
        return 1;
    int pfd = pidfd_open(pid);
    long r = pfd < 0 ? -1 : syscall(SYS_pidfd_getfd, pfd, 0, 0);
    if (r >= 0 || errno != EPERM) {
        fail("getfd: pidfd_getfd from a set-group-id program", r, errno);
        e = 1;
    }
    close(pfd);
    reap(pid);
    snprintf(prog, sizeof prog, "%s/plain", dir);
    if (run_held(prog, &pid) < 0)
        return 1;
    pfd = pidfd_open(pid);
    r = pfd < 0 ? -1 : syscall(SYS_pidfd_getfd, pfd, 0, 0);
    if (r < 0) {
        fail("getfd: pidfd_getfd from the plain program", r, errno);
        e = 1;
    }
    close(pfd);
    reap(pid);
    return e;
}

/* ---- mem ---- */

/* (as the set-user-id copy) fd 3: /proc/<old self>/mem; write our own
   secret through it, as a set-uid program writes to a descriptor it was
   handed. 0: it is untouched. */
static int victim(void)
{
    if (pwrite(3, "PWNED", 6, (off_t)(uintptr_t)secret) > 0 && secret[0] == 'u')
        return 2;                       /* (a write that claims to have worked) */
    return strcmp((const char *)secret, "untouched") == 0 ? 0 : 1;
}

static int mem_case(void)
{
    char prog[64];
    snprintf(prog, sizeof prog, "%s/suid", dir);
    pid_t c = fork();
    if (c == 0) {
        int fd = open("/proc/self/mem", O_RDWR);
        if (fd < 0)
            _exit(93);
        dup2(fd, 3);
        execl(prog, prog, "--victim", (char *)0);
        _exit(94);
    }
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fail("mem: the set-uid program wrote itself through /proc/self/mem opened before", st, 0);
        return 1;
    }
    return 0;
}

static int memparent_case(void)
{
    char prog[64], path[64];
    snprintf(prog, sizeof prog, "%s/suid", dir);
    int go[2], p[2];
    if (pipe(go) < 0 || pipe(p) < 0)
        return 1;
    pid_t c = fork();
    if (c == 0) {
        char x;
        if (read(go[0], &x, 1) != 1)
            _exit(95);
        dup2(p[1], 3);
        execl(prog, prog, "--hold", (char *)0);
        _exit(96);
    }
    close(p[1]);
    snprintf(path, sizeof path, "/proc/%d/mem", c);
    int fd = open(path, O_RDWR);
    int e = 0;
    if (fd < 0) {
        fail("memparent: open the child's mem before its exec", fd, errno);
        e = 1;
    }
    if (write(go[1], "g", 1) != 1)
        e = 1;
    wait_ready(p[0]);
    if (fd >= 0) {
        long r = pwrite(fd, "PWNED", 6, (off_t)(uintptr_t)secret);
        if (r > 0) {
            fail("memparent: wrote the set-uid image through a mem opened before", r, errno);
            e = 1;
        }
        char buf[8];
        r = pread(fd, buf, sizeof buf, (off_t)(uintptr_t)secret);
        if (r > 0) {
            fail("memparent: read the set-uid image through a mem opened before", r, errno);
            e = 1;
        }
        close(fd);
    }
    reap(c);
    return e;
}

/* ---- pers ---- */

static int pers_case(void)
{
    char prog[64];
    snprintf(prog, sizeof prog, "%s/suid", dir);
    pid_t c = fork();
    if (c == 0) {
        personality(ADDR_NO_RANDOMIZE);
        execl(prog, prog, "--pers", (char *)0);
        _exit(97);
    }
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fail("pers: ADDR_NO_RANDOMIZE kept across a set-uid exec", st, 0);
        return 1;
    }
    return 0;
}

/* ---- pgrp ---- */

static pid_t root_member;

static int pgrp_case(void)
{
    int p[2];
    if (setpgid(0, root_member) < 0 || pipe(p) < 0) {
        fail("pgrp: join the group", -1, errno);
        return 1;
    }
    signal(SIGTERM, SIG_IGN);           /* (we are in the group too) */
    pid_t w = fork();
    if (w == 0) {
        signal(SIGTERM, SIG_DFL);
        hold(p[1]);
    }
    wait_ready(p[0]);
    int pfd = pidfd_open(w);
    long r = syscall(SYS_pidfd_send_signal, pfd, SIGTERM, 0, PIDFD_SIGNAL_PROCESS_GROUP);
    int e = 0;
    if (r != 0) {
        fail("pgrp: signal the group through a member's pidfd", r, errno);
        e = 1;
    }
    int st;
    if (waitpid(w, &st, 0) != w || !WIFSIGNALED(st) || WTERMSIG(st) != SIGTERM) {
        fail("pgrp: the user's member got it", st, errno);
        e = 1;
    }
    return e;
}

/* ---- proc and ids (any user) ---- */

static int proc_case(void)
{
    int e = 0;
    char buf[256];
    int fd = open("/proc/1/maps", O_RDONLY);
    if (fd >= 0) {
        long r = read(fd, buf, sizeof buf);
        if (r > 0) {
            fail("proc: read /proc/1/maps (a root process's)", r, 0);
            e = 1;
        }
        close(fd);
    }
    static const char *const links[] = { "/proc/1/cwd", "/proc/1/exe", "/proc/1/fd/0", "/proc/1/ns/net" };
    for (unsigned i = 0; i < sizeof links / sizeof links[0]; i++) {
        long r = readlink(links[i], buf, sizeof buf);
        if (r >= 0) {
            buf[r < (long)sizeof buf ? r : (long)sizeof buf - 1] = 0;
            char what[64];
            snprintf(what, sizeof what, "proc: readlink %s", links[i]);
            fail(what, r, 0);
            e = 1;
        }
    }
    /* our own: still there */
    fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0 || read(fd, buf, sizeof buf) <= 0) {
        fail("proc: our own maps", fd, errno);
        e = 1;
    }
    if (fd >= 0)
        close(fd);
    return e;
}

static int ids_case(void)
{
    int e = 0;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        fail("ids: socketpair", -1, errno);
        return 1;
    }
    char path[64], link[64], want[64];
    struct stat st;
    snprintf(path, sizeof path, "/proc/self/fd/%d", sv[0]);
    long r = readlink(path, link, sizeof link - 1);
    if (r < 0 || fstat(sv[0], &st) < 0) {
        fail("ids: readlink of a socket's fd", r, errno);
        return 1;
    }
    link[r] = 0;
    snprintf(want, sizeof want, "socket:[%llu]", (unsigned long long)st.st_ino);
    if (strcmp(link, want) != 0) {
        printf("accesstest: FAIL ids: fd link %s, st_ino %llu\n", link, (unsigned long long)st.st_ino);
        e = 1;
    }
    /* stat through the link: the socket itself (ticket 0121), as Linux's */
    struct stat ls;
    if (stat(path, &ls) < 0 || !S_ISSOCK(ls.st_mode) || ls.st_ino != st.st_ino) {
        printf("accesstest: FAIL stat of a socket's fd link: errno %d, mode %o, ino %llu (want %llu)\n", errno,
               ls.st_mode, (unsigned long long)ls.st_ino, (unsigned long long)st.st_ino);
        e = 1;
    }
    if (open(path, O_RDWR) >= 0 || errno != ENXIO) {
        printf("accesstest: FAIL open of a socket's fd link: errno %d (want ENXIO)\n", errno);
        e = 1;
    }
    int pp[2];
    if (pipe(pp) == 0) {
        snprintf(path, sizeof path, "/proc/self/fd/%d", pp[0]);
        r = readlink(path, link, sizeof link - 1);
        if (r > 0 && fstat(pp[0], &st) == 0) {
            link[r] = 0;
            snprintf(want, sizeof want, "pipe:[%llu]", (unsigned long long)st.st_ino);
            if (strcmp(link, want) != 0) {
                printf("accesstest: FAIL ids: fd link %s, st_ino %llu\n", link, (unsigned long long)st.st_ino);
                e = 1;
            }
            if (stat(path, &ls) < 0 || !S_ISFIFO(ls.st_mode) || ls.st_ino != st.st_ino) {
                printf("accesstest: FAIL stat of a pipe's fd link: errno %d, mode %o, ino %llu (want %llu)\n", errno,
                       ls.st_mode, (unsigned long long)ls.st_ino, (unsigned long long)st.st_ino);
                e = 1;
            }
            /* opened: the same pipe (what /dev/stdin is for a shell's pipeline) */
            snprintf(path, sizeof path, "/proc/self/fd/%d", pp[1]);
            int w = open(path, O_WRONLY);
            char got[8] = "";
            if (w < 0 || write(w, "hi", 2) != 2 || read(pp[0], got, sizeof got) != 2 || memcmp(got, "hi", 2) != 0) {
                printf("accesstest: FAIL open of a pipe's fd link: errno %d\n", errno);
                e = 1;
            }
            if (w >= 0)
                close(w);
            /* the read end opened after every writer is gone (bash's
               <(echo hi): cat opens /dev/fd/63 once the subshell exited):
               no wait for a writer, the data, then end of file */
            if (write(pp[1], "yo", 2) == 2) {
                close(pp[1]);
                pp[1] = -1;
                snprintf(path, sizeof path, "/proc/self/fd/%d", pp[0]);
                alarm(5);
                int rd = open(path, O_RDONLY);
                long n1 = rd >= 0 ? read(rd, got, sizeof got) : -1, n2 = rd >= 0 ? read(rd, got + 2, 4) : -1;
                alarm(0);
                if (rd < 0 || n1 != 2 || memcmp(got, "yo", 2) != 0 || n2 != 0) {
                    printf("accesstest: FAIL a pipe's read end reopened with no writer: errno %d, %ld, %ld\n", errno, n1, n2);
                    e = 1;
                }
                if (rd >= 0)
                    close(rd);
            }
            close(pp[0]);
            if (pp[1] >= 0)
                close(pp[1]);
        }
    }
    /* /proc/net/unix: the first column (Num) is no address */
    FILE *f = fopen("/proc/net/unix", "r");
    char line[512];
    if (f && fgets(line, sizeof line, f)) {
        while (fgets(line, sizeof line, f))
            if (strtoull(line, 0, 16) != 0) {
                printf("accesstest: FAIL ids: /proc/net/unix shows %.18s\n", line);
                e = 1;
                break;
            }
    }
    if (f)
        fclose(f);
    return e;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--hold") == 0)
        hold(3);
    if (argc > 1 && strcmp(argv[1], "--victim") == 0)
        return victim();
    if (argc > 1 && strcmp(argv[1], "--pers") == 0)
        return (personality(0xffffffff) & ADDR_NO_RANDOMIZE) ? 1 : 0;
    setvbuf(stdout, 0, _IONBF, 0);
    if (getuid() != 0) {
        printf("accesstest: not root: the set-up cases skipped\n");
        bad |= proc_case() | ids_case();
        if (!bad)
            printf("accesstest: ok\n");
        return bad;
    }

    /* set-up: the copies of this program */
    mkdir(dir, 0755);
    chmod(dir, 0755);
    static const char *const copies[] = { "suid", "sgid", "plain" };
    static const mode_t modes[] = { 04755, 02755, 0755 };
    for (int i = 0; i < 3; i++) {
        char path[64], buf[65536];
        snprintf(path, sizeof path, "%s/%s", dir, copies[i]);
        unlink(path);
        int in = open("/proc/self/exe", O_RDONLY), out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
        ssize_t n;
        while ((n = read(in, buf, sizeof buf)) > 0)
            if (write(out, buf, (size_t)n) != n)
                bad = 1;
        close(in);
        close(out);
        if (i == 1 && chown(path, 0, 50) < 0)
            bad = 1;
        chmod(path, modes[i]);
    }

    capped = holder(1);
    plain = holder(0);
    as_user("caps", caps_case);
    reap(capped);
    reap(plain);

    as_user("getfd", getfd_case);
    as_user("mem", mem_case);
    as_user("memparent", memparent_case);
    as_user("pers", pers_case);

    int p[2];
    if (pipe(p) == 0) {
        root_member = fork();
        if (root_member == 0) {
            setpgid(0, 0);
            hold(p[1]);
        }
        wait_ready(p[0]);
        as_user("pgrp", pgrp_case);
        int st;
        if (waitpid(root_member, &st, WNOHANG) != 0)
            fail("pgrp: the root member was signalled", st, 0);
        reap(root_member);
    }

    as_user("proc", proc_case);
    as_user("ids", ids_case);
    if (!bad)
        printf("accesstest: ok\n");
    return bad;
}

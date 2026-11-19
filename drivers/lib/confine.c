/* confine: see confine.h. Linux's interfaces (unshare, mount, chroot,
   setuid, prctl, seccomp), as Rainyday implements them. */
#define _GNU_SOURCE
#include "confine.h"
#include <errno.h>
#include <grp.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

int confine_user_ids(const char *user, uid_t *uid, gid_t *gid)
{
    char *end;
    unsigned long u = strtoul(user, &end, 10);
    if (end != user && (!*end || *end == ':')) {
        *uid = (uid_t)u;
        *gid = *end ? (gid_t)strtoul(end + 1, 0, 10) : (gid_t)u;
        return 0;
    }
    FILE *f = fopen("/etc/passwd", "r");
    char line[512];
    size_t n = strlen(user);
    int r = -1;
    while (f && r < 0 && fgets(line, sizeof line, f))
        if (!strncmp(line, user, n) && line[n] == ':') {   /* name:x:uid:gid:... */
            char *p = strchr(line + n + 1, ':');
            if (p) {
                *uid = (uid_t)strtoul(p + 1, &p, 10);
                if (*p == ':') {
                    *gid = (gid_t)strtoul(p + 1, 0, 10);
                    r = 0;
                }
            }
        }
    if (f)
        fclose(f);
    return r;
}

#define MAXCALLS 128

int confine_syscalls(const int *allowed, int n)
{
#ifdef __x86_64__
    if (n < 0 || n > MAXCALLS) {
        errno = EINVAL;
        return -1;
    }
    /* tgkill (raise, abort) only to its own threads: a sibling driver
       running as the same user is not to be signalled */
    int calls[MAXCALLS], m = 0, tgkill = 0;
    for (int i = 0; i < n; i++)
        if (allowed[i] == SYS_tgkill)
            tgkill = 1;
        else
            calls[m++] = allowed[i];
    struct sock_filter f[MAXCALLS + 10];
    int k = 0;
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    /* then: tgkill to its check (if allowed); each call, a match jumping to
       the ALLOW at the end; EPERM; the check (its tgid, args[0]); ALLOW */
    int allow = k + (tgkill ? 1 : 0) + m + 1 + (tgkill ? 3 : 0);
    if (tgkill) {
        f[k] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_tgkill, (unsigned char)(m + 1), 0);
        k++;
    }
    for (int i = 0; i < m; i++, k++)
        f[k] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)calls[i], (unsigned char)(allow - k - 1), 0);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
    if (tgkill) {
        f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)getpid(), 1, 0);
        f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
    }
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    struct sock_fprog prog = { (unsigned short)k, f };
    /* every thread (a rump kernel has started its own by now); with TSYNC,
       a positive result is a thread that could not be given it */
    long r = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &prog);
    if (r > 0)
        errno = ESRCH;
    return r ? -1 : 0;
#else
    (void)allowed;
    (void)n;
    errno = ENOSYS;
    return -1;                          /* (the callers' lists are x86-64's) */
#endif
}

/* An empty root: a mount namespace of its own (nothing mounted here is
   seen outside), an empty read-only tmpfs mounted in it on a directory
   there is, and that made the root and the working directory. Without
   CAP_SYS_CHROOT (gone with root) there is no way back out: nothing it
   holds is a directory outside. As on Linux, only the calling thread
   moves (threads have their own root and namespace once one unshares):
   threads started before, rump's, keep the old view, behind the filter. */
int confine_empty_root(void)
{
    static const char *const at[] = { "/var/empty", "/tmp", "/mnt", "/dev", "/" };
    if (unshare(CLONE_NEWNS) < 0)
        return -1;
    /* nothing propagates back (Linux's / is often shared); EINVAL: the
       root is not a mount (an initramfs), and nothing propagates anyway */
    if (mount("none", "/", 0, MS_REC | MS_PRIVATE, 0) < 0 && errno != EINVAL)
        return -1;
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        struct stat st;
        if (stat(at[i], &st) < 0 || !S_ISDIR(st.st_mode))
            continue;
        if (mount("confine", at[i], "tmpfs", MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, 0) < 0)
            continue;
        if (chroot(at[i]) < 0 || chdir("/") < 0)
            return -1;
        return 0;
    }
    errno = ENOENT;
    return -1;
}

int confine_become(const char *who, const char *user, const int *allowed, int n)
{
    uid_t uid;
    gid_t gid;
    if (confine_user_ids(user, &uid, &gid) < 0) {
        fprintf(stderr, "%s: no user %s\n", who, user);
        return -1;
    }
    if (confine_empty_root() < 0) {
        fprintf(stderr, "%s: an empty root: %s\n", who, strerror(errno));
        return -1;
    }
    if (setgroups(0, 0) < 0 || setgid(gid) < 0 || setuid(uid) < 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) {
        fprintf(stderr, "%s: becoming %s: %s\n", who, user, strerror(errno));
        return -1;
    }
    if (confine_syscalls(allowed, n) < 0) {
        fprintf(stderr, "%s: seccomp: %s\n", who, strerror(errno));
        return -1;
    }
    return 0;
}

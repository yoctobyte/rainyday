/* confine: see confine.h. Linux's interfaces (setuid, prctl, seccomp), as
   Rainyday implements them. */
#include "confine.h"
#include <errno.h>
#include <grp.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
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
    struct sock_filter f[MAXCALLS + 6];
    int k = 0;
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    for (int i = 0; i < n; i++)         /* the nth: on a match, jump to the ALLOW at the end */
        f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)allowed[i], (unsigned char)(n - i), 0);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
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

int confine_become(const char *who, const char *user, const int *allowed, int n)
{
    uid_t uid;
    gid_t gid;
    if (confine_user_ids(user, &uid, &gid) < 0) {
        fprintf(stderr, "%s: no user %s\n", who, user);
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

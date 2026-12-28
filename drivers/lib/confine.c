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
#include <stdint.h>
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
#if defined __x86_64__
#define OUR_ARCH AUDIT_ARCH_X86_64
#elif defined __aarch64__
#define OUR_ARCH AUDIT_ARCH_AARCH64
#elif defined __arm__ && defined __ARM_EABI__ && !defined __ARMEB__
#define OUR_ARCH AUDIT_ARCH_ARM
#elif defined __riscv && __riscv_xlen == 64
#define OUR_ARCH AUDIT_ARCH_RISCV64
#elif defined __riscv
#define OUR_ARCH AUDIT_ARCH_RISCV32
#elif defined __loongarch64
#define OUR_ARCH AUDIT_ARCH_LOONGARCH64
#elif defined __powerpc64__ && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define OUR_ARCH AUDIT_ARCH_PPC64LE
#elif defined __s390x__
#define OUR_ARCH AUDIT_ARCH_S390X
#elif defined __mips__ && !defined __mips64 && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define OUR_ARCH AUDIT_ARCH_MIPS
#elif defined __i386__
#define OUR_ARCH AUDIT_ARCH_I386
#endif                                  /* (another: not confined by calls, and says so) */

/* a call's first argument as the filter loads it, 32 bits: the lower half */
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define ARG0 (offsetof(struct seccomp_data, args[0]) + 4)
#else
#define ARG0 offsetof(struct seccomp_data, args[0])
#endif

int confine_syscalls(const int *allowed, int n)
{
#ifdef OUR_ARCH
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
    f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, OUR_ARCH, 1, 0);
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
        f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, ARG0);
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
    return -1;
#endif
}

/* An empty root: a mount namespace of its own (nothing mounted here is
   seen outside), an empty read-only tmpfs mounted in it on a directory
   there is, and that made the root and the working directory. Without
   CAP_SYS_CHROOT (gone with root) there is no way back out: nothing it
   holds is a directory outside. As on Linux, only the calling thread
   moves (threads have their own root and namespace once one unshares):
   threads started before, rump's, keep the old view, behind the filter. */
/* a mountinfo path's escapes (\040 a space, \011, \012, \134) undone in place */
static void unescape(char *s)
{
    char *o = s;
    for (; *s; s++)
        if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' && s[3] <= '7') {
            *o++ = (char)((s[1] - '0') * 64 + (s[2] - '0') * 8 + (s[3] - '0'));
            s += 3;
        } else
            *o++ = *s;
    *o = 0;
}

/* path is dir itself or beneath it */
static int under(const char *path, const char *dir)
{
    size_t l = strlen(dir);
    return strcmp(dir, "/") == 0 || (strncmp(path, dir, l) == 0 && (path[l] == 0 || path[l] == '/'));
}

/* The namespace's copies of every mount but those on the way to keep (the
   root, what keep is on, keep's own) detached: unreachable from the chroot
   anyway, but a copy held here would keep its filesystem mounted after the
   rest of the system unmounted it (a FUSE server's own mount never ending,
   a USB disk's ext2 kept by a driver started after it was mounted). The
   deepest first; what cannot be read or detached is left. */
static void detach_others(const char *keep)
{
    FILE *f = fopen("/proc/self/mountinfo", "re");
    if (!f)
        return;
    char line[4096], *pts[256];
    int n = 0;
    while (n < 256 && fgets(line, sizeof line, f)) {
        char *fld = line, *mp = 0;
        for (int i = 0; i < 5 && fld; i++) {     /* id parent major:minor root MOUNTPOINT */
            char *sp = strchr(fld, ' ');
            if (i == 4)
                mp = fld;
            if (sp)
                *sp = 0;
            fld = sp ? sp + 1 : 0;
        }
        if (!mp)
            continue;
        unescape(mp);
        if (under(keep, mp))
            continue;                   /* (the root, what keep is on, keep) */
        pts[n] = strdup(mp);
        if (pts[n])
            n++;
    }
    fclose(f);
    for (int i = n - 1; i >= 0; i--) {  /* (mountinfo lists parents first) */
        umount2(pts[i], MNT_DETACH);
        free(pts[i]);
    }
}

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
        detach_others(at[i]);           /* (before the tmpfs hides what is mounted beneath at[i]) */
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

/* mkdir -p, inside base */
static int make_dirs(const char *base, const char *path)
{
    char p[512];
    snprintf(p, sizeof p, "%s%s", base, path);
    for (char *s = p + strlen(base) + 1; ; s++) {
        if (*s == '/' || !*s) {
            char c = *s;
            *s = 0;
            if (mkdir(p, 0755) < 0 && errno != EEXIST)
                return -1;
            *s = c;
            if (!c)
                return 0;
        }
    }
}

static int bind_in(const char *base, const char *path, int ro)
{
    char to[512];
    snprintf(to, sizeof to, "%s%s", base, path);
    if (make_dirs(base, path) < 0 || mount(path, to, 0, MS_BIND | MS_REC, 0) < 0)
        return -1;
    if (ro && mount(0, to, 0, MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NOEXEC, 0) < 0)
        return -1;
    return 0;
}

int confine_root_with(const char *const *rw, const char *const *ro)
{
    /* (not / nor /dev: the paths bound in must still be there to bind) */
    static const char *const at[] = { "/var/empty", "/tmp", "/mnt" };
    if (unshare(CLONE_NEWNS) < 0)
        return -1;
    if (mount("none", "/", 0, MS_REC | MS_PRIVATE, 0) < 0 && errno != EINVAL)
        return -1;
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        struct stat st;
        if (stat(at[i], &st) < 0 || !S_ISDIR(st.st_mode))
            continue;
        if (mount("confine", at[i], "tmpfs", MS_NOSUID | MS_NOEXEC, "size=64k") < 0)
            continue;
        for (int k = 0; rw && rw[k]; k++)
            if (bind_in(at[i], rw[k], 0) < 0)
                return -1;
        for (int k = 0; ro && ro[k]; k++)
            if (bind_in(at[i], ro[k], 1) < 0)
                return -1;
        if (mount(0, at[i], 0, MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NOEXEC, 0) < 0)
            return -1;
        if (chroot(at[i]) < 0 || chdir("/") < 0)
            return -1;
        return 0;
    }
    errno = ENOENT;
    return -1;
}

int confine_drop_caps(void)
{
    for (int c = 0; c < 64; c++)
        if (prctl(PR_CAPBSET_DROP, c, 0, 0, 0) < 0 && errno != EINVAL)
            return -1;
    struct { uint32_t version; int pid; } h = { 0x20080522, 0 };     /* _LINUX_CAPABILITY_VERSION_3 */
    struct { uint32_t effective, permitted, inheritable; } d[2];
    memset(d, 0, sizeof d);
    if (syscall(SYS_capset, &h, d) < 0)
        return -1;
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
}

/* Rainyday: POSIX ACLs (system.posix_acl_access, system.posix_acl_default),
   as root, in the directory given (or /tmp). An access ACL decides who may
   read, write and search, through its mask; setting one sets the mode's
   group bits from the mask, and one the mode says as well is not kept;
   chmod changes the ACL; a default ACL on a directory is what is made in
   it starts with, masked by the mode asked for, the umask left out; the
   value's form is checked as Linux checks it; only the owner sets one.
   Given a directory, it leaves acl.dir there: a default ACL, and a file
   and a directory in it that took theirs from it. Prints "acltest: ok". */
#define _GNU_SOURCE
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#define USER_OBJ  0x01
#define USER      0x02
#define GROUP_OBJ 0x04
#define GROUP     0x08
#define MASK      0x10
#define OTHER     0x20
#define NOID      0xFFFFFFFFu

static const char *ACC = "system.posix_acl_access", *DEF = "system.posix_acl_default";
static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("acltest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

struct ent { uint16_t tag, perm; uint32_t id; };
struct acl { uint32_t version; struct ent e[16]; };

/* entries as tag,perm,id triples, n of them */
static int set_acl(const char *path, const char *which, int n, const uint32_t *t)
{
    struct acl a = { htole32(2), { { 0, 0, 0 } } };
    for (int i = 0; i < n; i++) {
        a.e[i].tag = htole16((uint16_t)t[3 * i]);
        a.e[i].perm = htole16((uint16_t)t[3 * i + 1]);
        a.e[i].id = htole32(t[3 * i + 2]);
    }
    return setxattr(path, which, &a, 4 + 8 * (size_t)n, 0);
}

/* the ACL read back is exactly these entries */
static int acl_is(const char *path, const char *which, int n, const uint32_t *t)
{
    struct acl a;
    ssize_t k = getxattr(path, which, &a, sizeof a);
    if (k != 4 + 8 * n || le32toh(a.version) != 2) {
        printf("acltest: %s %s is %zd bytes\n", path, which, k);
        return 0;
    }
    for (int i = 0; i < n; i++)
        if (le16toh(a.e[i].tag) != t[3 * i] || le16toh(a.e[i].perm) != t[3 * i + 1] || le32toh(a.e[i].id) != t[3 * i + 2]) {
            printf("acltest: entry %d is %x %x %x\n", i, a.e[i].tag, a.e[i].perm, a.e[i].id);
            return 0;
        }
    return 1;
}

static unsigned mode_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? st.st_mode & 07777 : 0xFFFF;
}

/* as uid (gid uid, and one more group): open path with flags; the errno, or 0 */
static int try_as(uid_t uid, gid_t extra, const char *path, int flags)
{
    pid_t pid = fork();
    if (pid == 0) {
        gid_t g = extra;
        if (setgroups(extra ? 1 : 0, &g) || setgid(uid) || setuid(uid))
            _exit(99);
        int fd = open(path, flags);
        _exit(fd >= 0 ? 0 : errno);
    }
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* as uid: set an ACL; the errno, or 0 */
static int set_as(uid_t uid, const char *path, int n, const uint32_t *t)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (setgroups(0, 0) || setgid(uid) || setuid(uid))
            _exit(99);
        _exit(set_acl(path, ACC, n, t) == 0 ? 0 : errno);
    }
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(int argc, char **argv)
{
    if (geteuid() != 0) {
        printf("acltest: ok (not root: nothing to try)\n");
        return 0;
    }
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    char f[256], d[256], d2[256], sub[300], g[300], h[300], ln[256];
    snprintf(f, sizeof f, "%s/acl.%d", dir, getpid());
    snprintf(d, sizeof d, "%s/acld.%d", dir, getpid());
    snprintf(d2, sizeof d2, "%s/acle.%d", dir, getpid());
    snprintf(sub, sizeof sub, "%s/sub", d);
    snprintf(g, sizeof g, "%s/file", d);
    snprintf(h, sizeof h, "%s/file", d2);
    snprintf(ln, sizeof ln, "%s/acl.link.%d", dir, getpid());
    umask(022);
    int fd = open(f, O_RDWR | O_CREAT | O_TRUNC, 0640);
    check("create", fd >= 0 && write(fd, "x", 1) == 1);
    close(fd);
    check("chown", chown(f, 0, 0) == 0);

    /* none yet */
    char buf[256];
    check("none", getxattr(f, ACC, buf, sizeof buf) == -1 && errno == ENODATA);

    /* a named user, through the mask */
    const uint32_t a1[] = { USER_OBJ, 6, NOID, USER, 4, 1000, GROUP_OBJ, 4, NOID, MASK, 6, NOID, OTHER, 0, NOID };
    check("set", set_acl(f, ACC, 5, a1) == 0);
    check("read back", acl_is(f, ACC, 5, a1));
    check("mode from the mask", mode_of(f) == 0660);
    check("named user reads", try_as(1000, 0, f, O_RDONLY) == 0);
    check("named user may not write", try_as(1000, 0, f, O_WRONLY) == EACCES);
    check("others may not read", try_as(1001, 0, f, O_RDONLY) == EACCES);
    char names[512];
    ssize_t nl = listxattr(f, names, sizeof names);
    check("listed", nl > 0 && memmem(names, (size_t)nl, ACC, strlen(ACC) + 1) != 0);

    /* the mask limits */
    const uint32_t a2[] = { USER_OBJ, 6, NOID, USER, 6, 1000, GROUP_OBJ, 4, NOID, MASK, 4, NOID, OTHER, 0, NOID };
    check("set 2", set_acl(f, ACC, 5, a2) == 0);
    check("mask limits", try_as(1000, 0, f, O_WRONLY) == EACCES && try_as(1000, 0, f, O_RDONLY) == 0);
    check("mode 0640", mode_of(f) == 0640);

    /* a named group, and the owning group */
    const uint32_t a3[] = { USER_OBJ, 6, NOID, GROUP_OBJ, 0, NOID, GROUP, 6, 1234, MASK, 6, NOID, OTHER, 4, NOID };
    check("set 3", set_acl(f, ACC, 5, a3) == 0);
    check("named group writes", try_as(1001, 1234, f, O_WRONLY) == 0);
    check("a group entry matched: not other", chown(f, 0, 1001) == 0 && try_as(1001, 0, f, O_RDONLY) == EACCES);
    check("other reads", try_as(1002, 0, f, O_RDONLY) == 0);
    check("chown", chown(f, 0, 0) == 0);

    /* chmod writes the ACL */
    check("chmod", chmod(f, 0604) == 0);
    const uint32_t a3c[] = { USER_OBJ, 6, NOID, GROUP_OBJ, 0, NOID, GROUP, 6, 1234, MASK, 0, NOID, OTHER, 4, NOID };
    check("chmod changed the ACL", acl_is(f, ACC, 5, a3c));
    check("mask 0 now", try_as(1001, 1234, f, O_WRONLY) == EACCES);

    /* one the mode says as well: not kept */
    const uint32_t a4[] = { USER_OBJ, 7, NOID, GROUP_OBJ, 4, NOID, OTHER, 4, NOID };
    check("set plain", set_acl(f, ACC, 3, a4) == 0);
    check("plain not kept", getxattr(f, ACC, buf, sizeof buf) == -1 && errno == ENODATA);
    check("plain sets the mode", mode_of(f) == 0744);
    check("remove none", removexattr(f, ACC) == 0);

    /* checked as Linux checks it */
    const uint32_t noother[] = { USER_OBJ, 6, NOID, GROUP_OBJ, 4, NOID };
    check("no other", set_acl(f, ACC, 2, noother) == -1 && errno == EINVAL);
    const uint32_t nomask[] = { USER_OBJ, 6, NOID, USER, 4, 7, GROUP_OBJ, 4, NOID, OTHER, 0, NOID };
    check("no mask", set_acl(f, ACC, 4, nomask) == -1 && errno == EINVAL);
    const uint32_t order[] = { GROUP_OBJ, 4, NOID, USER_OBJ, 6, NOID, OTHER, 0, NOID };
    check("out of order", set_acl(f, ACC, 3, order) == -1 && errno == EINVAL);
    const uint32_t perm8[] = { USER_OBJ, 8, NOID, GROUP_OBJ, 4, NOID, OTHER, 0, NOID };
    check("bad perm", set_acl(f, ACC, 3, perm8) == -1 && errno == EINVAL);
    const uint32_t tag[] = { USER_OBJ, 6, NOID, 0x40, 4, NOID, GROUP_OBJ, 4, NOID, OTHER, 0, NOID };
    check("bad tag", set_acl(f, ACC, 4, tag) == -1 && errno == EINVAL);
    uint32_t v1[3] = { htole32(1), htole32(0x60001), NOID };
    check("version", setxattr(f, ACC, v1, 12, 0) == -1 && errno == EOPNOTSUPP);
    uint32_t v2[3] = { htole32(2), htole32(0x60001), NOID };
    check("odd size", setxattr(f, ACC, v2, 6, 0) == -1 && errno == EINVAL);
    check("short", setxattr(f, ACC, v2, 3, 0) == -1 && errno == EINVAL);
    check("other system name", setxattr(f, "system.other", "x", 1, 0) == -1 && errno == EOPNOTSUPP);
    check("owner only", set_as(1000, f, 5, a1) == EPERM);
    check("default on a file", set_acl(f, DEF, 3, a4) == -1 && errno == EACCES);
    check("no default on a file", getxattr(f, DEF, buf, sizeof buf) == -1 && errno == ENODATA);
    check("symlink", symlink(f, ln) == 0 && lsetxattr(ln, ACC, buf, 0, 0) == -1 && errno == EOPNOTSUPP);
    unlink(ln);

    /* search through an ACL */
    check("mkdir", mkdir(d, 0700) == 0);
    const uint32_t dx[] = { USER_OBJ, 7, NOID, USER, 1, 1000, GROUP_OBJ, 0, NOID, MASK, 1, NOID, OTHER, 0, NOID };
    check("dir acl", set_acl(d, ACC, 5, dx) == 0);
    fd = open(g, O_RDWR | O_CREAT, 0644);
    close(fd);
    check("searched", try_as(1000, 0, g, O_RDONLY) == 0 && try_as(1001, 0, g, O_RDONLY) == EACCES);
    unlink(g);

    /* a default ACL: what is made inside starts with it; no umask */
    const uint32_t dd[] = { USER_OBJ, 7, NOID, USER, 7, 1000, GROUP_OBJ, 5, NOID, MASK, 7, NOID, OTHER, 1, NOID };
    check("default", set_acl(d, DEF, 5, dd) == 0 && acl_is(d, DEF, 5, dd));
    umask(077);
    fd = open(g, O_RDWR | O_CREAT, 0666);
    check("create inside", fd >= 0);
    close(fd);
    const uint32_t gi[] = { USER_OBJ, 6, NOID, USER, 7, 1000, GROUP_OBJ, 5, NOID, MASK, 6, NOID, OTHER, 0, NOID };
    check("inherited", acl_is(g, ACC, 5, gi));
    check("inherited mode", mode_of(g) == 0660);
    check("a file has no default", getxattr(g, DEF, buf, sizeof buf) == -1 && errno == ENODATA);
    check("subdirectory", mkdir(sub, 0777) == 0 && acl_is(sub, DEF, 5, dd) && acl_is(sub, ACC, 5, dd) &&
                          mode_of(sub) == 0771);
    /* a default ACL the mode can say: the mode only */
    check("mkdir 2", mkdir(d2, 0755) == 0);
    const uint32_t dp[] = { USER_OBJ, 7, NOID, GROUP_OBJ, 4, NOID, OTHER, 0, NOID };
    check("plain default", set_acl(d2, DEF, 3, dp) == 0 && acl_is(d2, DEF, 3, dp));
    fd = open(h, O_RDWR | O_CREAT, 0666);
    close(fd);
    check("plain inherited", mode_of(h) == 0640 && getxattr(h, ACC, buf, sizeof buf) == -1 && errno == ENODATA);
    check("remove default", removexattr(d2, DEF) == 0 && getxattr(d2, DEF, buf, sizeof buf) == -1 && errno == ENODATA);
    unlink(h);
    fd = open(h, O_RDWR | O_CREAT, 0666);
    close(fd);
    check("umask again", mode_of(h) == 0600);
    umask(022);

    unlink(h);
    rmdir(d2);
    unlink(f);
    char kd[256];
    snprintf(kd, sizeof kd, "%s/acl.dir", dir);
    if (argc > 1 && access(kd, F_OK) != 0) {
        rename(d, kd);                  /* for fsck and debugfs: a file and a directory in it */
    } else {
        unlink(g);
        rmdir(sub);
        rmdir(d);
    }
    if (!bad)
        printf("acltest: ok\n");
    return bad;
}

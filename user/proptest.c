/* Rainyday: mount propagation (ticket 0078), as root, in a tmpfs of its
   own. A shared mount and its bind are peers ("shared:N" alike); a mount
   on one shows on the other, an unmount too. A slave gets its master's
   mounts, not the other way. Private: nothing. Unbindable: no bind (EINVAL).
   A mount namespace copy keeps peers: the child's mount shows here. Runs on
   Linux the same (unshare -m --propagation private). Prints "proptest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static char D[64];

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("proptest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static char *at(const char *rel)
{
    static char b[4][128];
    static int i;
    i = (i + 1) & 3;
    snprintf(b[i], sizeof b[i], "%s/%s", D, rel);
    return b[i];
}

/* the mountinfo line of the top mount at path: its optional fields */
static int mi(const char *path, char *tags, size_t n)
{
    FILE *f = fopen("/proc/self/mountinfo", "r");
    char l[1024];
    int found = 0;
    while (f && fgets(l, sizeof l, f)) {
        char point[256];
        int k = 0;
        if (sscanf(l, "%*d %*d %*s %*s %255s %*s%n", point, &k) != 1 || strcmp(point, path) != 0)
            continue;
        char *dash = strstr(l + k, " - ");
        size_t len = dash ? (size_t)(dash - (l + k)) : 0;
        if (len >= n)
            len = n - 1;
        memcpy(tags, l + k, len);
        tags[len] = 0;
        found = 1;
    }
    if (f)
        fclose(f);
    return found;
}

static int group_of(const char *tags, const char *key)    /* "shared:", "master:" */
{
    const char *p = strstr(tags, key);
    return p ? atoi(p + strlen(key)) : 0;
}

int main(void)
{
    if (getuid() != 0) {
        printf("proptest: ok (not root: nothing to try)\n");
        return 0;
    }
    char ta[256], tb[256], tc[256];
    snprintf(D, sizeof D, "/tmp/proptest.%d", getpid());
    check("setup", mkdir(D, 0755) == 0 && mount("tmpfs", D, "tmpfs", 0, 0) == 0 &&
                   mount(0, D, 0, MS_PRIVATE, 0) == 0);
    check("dirs", mkdir(at("a"), 0755) == 0 && mkdir(at("b"), 0755) == 0 && mkdir(at("c"), 0755) == 0 &&
                  mkdir(at("d"), 0755) == 0);

    /* peers */
    check("a: tmpfs, shared", mount("tmpfs", at("a"), "tmpfs", 0, 0) == 0 && mount(0, at("a"), 0, MS_SHARED, 0) == 0);
    check("b: a bind of a", mount(at("a"), at("b"), 0, MS_BIND, 0) == 0);
    check("peers: one group", mi(at("a"), ta, sizeof ta) && mi(at("b"), tb, sizeof tb) &&
                              group_of(ta, "shared:") && group_of(ta, "shared:") == group_of(tb, "shared:"));
    check("a/x", mkdir(at("a/x"), 0755) == 0 && mount("tmpfs", at("a/x"), "tmpfs", 0, 0) == 0);
    check("a/x shows at b/x", mi(at("b/x"), tb, sizeof tb));
    check("umount a/x", umount(at("a/x")) == 0);
    check("b/x gone too", !mi(at("b/x"), tb, sizeof tb));

    /* a slave */
    check("c: a bind of a, a slave", mount(at("a"), at("c"), 0, MS_BIND, 0) == 0 &&
                                     mount(0, at("c"), 0, MS_SLAVE, 0) == 0);
    check("c: master, not shared", mi(at("a"), ta, sizeof ta) && mi(at("c"), tc, sizeof tc) &&
                                   group_of(tc, "master:") == group_of(ta, "shared:") && !group_of(tc, "shared:"));
    check("a/y", mkdir(at("a/y"), 0755) == 0 && mkdir(at("a/z"), 0755) == 0 && mount("tmpfs", at("a/y"), "tmpfs", 0, 0) == 0);
    check("a/y shows at c/y", mi(at("c/y"), tc, sizeof tc));
    check("c/z", mount("tmpfs", at("c/z"), "tmpfs", 0, 0) == 0);
    check("c/z not at a/z, b/z", !mi(at("a/z"), ta, sizeof ta) && !mi(at("b/z"), tb, sizeof tb));
    check("umount c/z, a/y", umount(at("c/z")) == 0 && umount(at("a/y")) == 0);
    check("c/y gone too", !mi(at("c/y"), tc, sizeof tc));

    /* private */
    check("c private", mount(0, at("c"), 0, MS_PRIVATE, 0) == 0 && mi(at("c"), tc, sizeof tc) &&
                       !group_of(tc, "master:") && !group_of(tc, "shared:"));
    check("a/w", mkdir(at("a/w"), 0755) == 0 && mount("tmpfs", at("a/w"), "tmpfs", 0, 0) == 0);
    check("a/w not at c/w", !mi(at("c/w"), tc, sizeof tc) && mi(at("b/w"), tb, sizeof tb));

    /* a namespace copy: peers across it */
    int go[2], done[2];
    check("pipes", pipe(go) == 0 && pipe(done) == 0 && mkdir(at("a/n"), 0755) == 0);
    pid_t ch = fork();
    if (ch == 0) {
        char b;
        int ok = unshare(CLONE_NEWNS) == 0 && mount("tmpfs", at("a/n"), "tmpfs", 0, 0) == 0;
        if (write(done[1], ok ? "y" : "n", 1) != 1)
            _exit(1);
        if (read(go[0], &b, 1) < 0)
            _exit(1);
        _exit(0);
    }
    char r = 0;
    check("child", read(done[0], &r, 1) == 1 && r == 'y');
    check("the child's a/n shows here, and at b/n", mi(at("a/n"), ta, sizeof ta) && mi(at("b/n"), tb, sizeof tb));
    if (write(go[1], "x", 1) != 1)
        bad = 1;
    waitpid(ch, 0, 0);
    umount(at("a/n"));

    /* unbindable */
    check("d unbindable", mount("tmpfs", at("d"), "tmpfs", 0, 0) == 0 && mount(0, at("d"), 0, MS_UNBINDABLE, 0) == 0 &&
                          mi(at("d"), tc, sizeof tc) && strstr(tc, "unbindable"));
    errno = 0;
    check("a bind of it: EINVAL", mount(at("d"), at("c/w"), 0, MS_BIND, 0) == -1 && errno == EINVAL);

    check("cleanup", umount2(D, MNT_DETACH) == 0 && rmdir(D) == 0);
    if (!bad)
        printf("proptest: ok\n");
    return bad;
}

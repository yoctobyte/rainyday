/* Rainyday: keyrings (add_key, request_key, keyctl; the unit KEYS). User
   keys added to the session keyring, read back, described, updated by a
   second add; logon keys never read back; request_key and KEYCTL_SEARCH
   finding them, ENOKEY for what is not there; a keyring read as serials;
   revoke, invalidate, a timeout; links (a cycle EDEADLK, unlink); the
   thread and process keyrings made on demand and not inherited by fork,
   the session keyring inherited; a new session joined; /proc/keys and
   /proc/key-users listing them, another uid not seeing them; the
   persistent keyring (another uid's: EPERM); another uid in its
   own session refused a root key (EACCES) and held to 200 keys (EDQUOT).
   Raw syscalls (no libkeyutils). Runs on Linux the same. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/keyctl.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("keystest: FAILED: " __VA_ARGS__); printf(" (errno %d)\n", errno); fflush(stdout); fails++; } } while (0)

static long add_key(const char *t, const char *d, const void *p, size_t n, int ring)
{
    return syscall(SYS_add_key, t, d, p, n, ring);
}
static long request_key(const char *t, const char *d, int dest)
{
    return syscall(SYS_request_key, t, d, (char *)0, dest);
}
static long kc(int op, long a, long b, long c, long d)
{
    return syscall(SYS_keyctl, op, a, b, c, d);
}

/* the line of /proc/keys for serial k, or "" */
static const char *proc_key(long k)
{
    static char l[512];
    char want[16];
    snprintf(want, sizeof want, "%08lx ", k);
    FILE *f = fopen("/proc/keys", "r");
    while (f && fgets(l, sizeof l, f))
        if (strncmp(l, want, 9) == 0) {
            fclose(f);
            return l;
        }
    if (f)
        fclose(f);
    l[0] = 0;
    return l;
}

static int status(pid_t pid)
{
    int st;
    if (waitpid(pid, &st, 0) != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
}

int main(void)
{
    char b[512];
    /* a fresh session of our own, so what we add is ours alone */
    long ses = kc(KEYCTL_JOIN_SESSION_KEYRING, 0, 0, 0, 0);
    if (ses < 0 && errno == ENOSYS) {
        printf("keystest: no keyrings (built without the unit KEYS)\n");
        return 1;
    }
    CHECK(ses > 0, "join an anonymous session: %ld", ses);
    CHECK(kc(KEYCTL_GET_KEYRING_ID, KEY_SPEC_SESSION_KEYRING, 0, 0, 0) == ses, "@s is the joined session");

    long k = add_key("user", "kt:one", "secret1", 7, KEY_SPEC_SESSION_KEYRING);
    CHECK(k > 0, "add_key user: %ld", k);
    long n = kc(KEYCTL_READ, k, (long)b, sizeof b, 0);
    CHECK(n == 7 && memcmp(b, "secret1", 7) == 0, "read back: %ld", n);
    CHECK(kc(KEYCTL_READ, k, 0, 0, 0) == 7, "read's length without a buffer");
    n = kc(KEYCTL_DESCRIBE, k, (long)b, sizeof b, 0);
    char want[64];
    snprintf(want, sizeof want, "user;%d;%d;", (int)getuid(), (int)getgid());
    CHECK(n > 0 && strncmp(b, want, strlen(want)) == 0 && strstr(b, ";kt:one"), "describe: %.*s", (int)(n > 0 ? n : 0), b);

    long k2 = add_key("user", "kt:one", "second22", 8, KEY_SPEC_SESSION_KEYRING);
    CHECK(k2 == k, "the same description again: the same key (%ld, %ld)", k2, k);
    n = kc(KEYCTL_READ, k, (long)b, sizeof b, 0);
    CHECK(n == 8 && memcmp(b, "second22", 8) == 0, "updated by the second add: %ld", n);
    CHECK(kc(KEYCTL_UPDATE, k, (long)"third", 5, 0) == 0, "KEYCTL_UPDATE");
    CHECK(kc(KEYCTL_READ, k, (long)b, sizeof b, 0) == 5, "read after update");

    long lg = add_key("logon", "svc:pw", "hunter2", 7, KEY_SPEC_SESSION_KEYRING);
    CHECK(lg > 0, "add_key logon: %ld", lg);
    errno = 0;
    CHECK(kc(KEYCTL_READ, lg, (long)b, sizeof b, 0) < 0 && errno == EOPNOTSUPP, "logon key read back");
    errno = 0;
    CHECK(add_key("logon", "nocolon", "x", 1, KEY_SPEC_SESSION_KEYRING) < 0 && errno == EINVAL, "logon without service:");
    errno = 0;
    CHECK(add_key("nosuchtype", "x", "x", 1, KEY_SPEC_SESSION_KEYRING) < 0 && errno == ENODEV, "unknown type");

    CHECK(request_key("user", "kt:one", 0) == k, "request_key finds it");
    errno = 0;
    CHECK(request_key("user", "kt:none", 0) < 0 && errno == ENOKEY, "request_key: not there");
    CHECK(kc(KEYCTL_SEARCH, ses, (long)"user", (long)"kt:one", 0) == k, "KEYCTL_SEARCH");

    /* a keyring read: its links' serials */
    n = kc(KEYCTL_READ, ses, (long)b, sizeof b, 0);
    int seen = 0;
    for (long i = 0; i + 4 <= n; i += 4) {
        int32_t s;
        memcpy(&s, b + i, 4);
        seen += s == k || s == lg;
    }
    CHECK(n == 8 && seen == 2, "the session lists both: %ld bytes, %d seen", n, seen);

    /* nested keyrings: a cycle refused, unlink */
    long r1 = add_key("keyring", "kt:ring1", 0, 0, KEY_SPEC_SESSION_KEYRING);
    long r2 = add_key("keyring", "kt:ring2", 0, 0, (int)r1);
    CHECK(r1 > 0 && r2 > 0, "keyrings: %ld %ld", r1, r2);
    errno = 0;
    CHECK(kc(KEYCTL_LINK, r1, r2, 0, 0) < 0 && errno == EDEADLK, "a cycle");
    CHECK(kc(KEYCTL_LINK, k, r2, 0, 0) == 0, "link into the nested one");
    CHECK(request_key("user", "kt:one", 0) == k, "found (twice linked)");
    CHECK(kc(KEYCTL_UNLINK, k, r2, 0, 0) == 0, "unlink");
    errno = 0;
    CHECK(kc(KEYCTL_UNLINK, k, r2, 0, 0) < 0 && errno == ENOENT, "unlink twice");

    /* thread and process keyrings: made on demand; not inherited */
    errno = 0;
    CHECK(kc(KEYCTL_GET_KEYRING_ID, KEY_SPEC_THREAD_KEYRING, 0, 0, 0) < 0 && errno == ENOKEY, "no thread keyring yet");
    long tk = kc(KEYCTL_GET_KEYRING_ID, KEY_SPEC_THREAD_KEYRING, 1, 0, 0);
    long pk = kc(KEYCTL_GET_KEYRING_ID, KEY_SPEC_PROCESS_KEYRING, 1, 0, 0);
    CHECK(tk > 0 && pk > 0 && tk != pk, "made: %ld %ld", tk, pk);
    long pkey = add_key("user", "kt:proc", "p", 1, KEY_SPEC_PROCESS_KEYRING);
    CHECK(request_key("user", "kt:proc", 0) == pkey, "found in the process keyring");
    pid_t pid = fork();
    if (pid == 0) {
        int bad = 0;
        bad |= kc(KEYCTL_GET_KEYRING_ID, KEY_SPEC_SESSION_KEYRING, 0, 0, 0) != ses;
        bad |= (kc(KEYCTL_GET_KEYRING_ID, KEY_SPEC_PROCESS_KEYRING, 0, 0, 0) >= 0) << 1;
        bad |= (kc(KEYCTL_GET_KEYRING_ID, KEY_SPEC_THREAD_KEYRING, 0, 0, 0) >= 0) << 2;
        bad |= (request_key("user", "kt:one", 0) != k) << 3;
        bad |= (request_key("user", "kt:proc", 0) >= 0) << 4;
        _exit(bad);
    }
    int st = status(pid);
    CHECK(st == 0, "fork's child: session kept, thread and process keyrings not (%d)", st);

    /* /proc/keys: ours, in Linux's format; /proc/key-users: our uid */
    {
        const char *l = proc_key(k);
        CHECK(*l && strstr(l, " user ") && strstr(l, "kt:one: 5\n") && strstr(l, " perm "), "/proc/keys: %s", l);
        l = proc_key(ses);
        CHECK(*l && strstr(l, " keyring ") && strstr(l, ": 3\n"), "/proc/keys, the session (two keys, a keyring): %s", l);
        FILE *f = fopen("/proc/key-users", "r");
        char u[256];
        int found = 0;
        while (f && fgets(u, sizeof u, f))
            found |= atoi(u) == (int)getuid() && strchr(u, ':');
        if (f)
            fclose(f);
        CHECK(found, "/proc/key-users lists our uid");
    }

    /* the persistent keyring: one per uid, linked where asked, the same
       each time, kept three days; another uid's: CAP_SETUID */
    {
        long p1 = kc(KEYCTL_GET_PERSISTENT, -1, KEY_SPEC_SESSION_KEYRING, 0, 0);
        long p2 = kc(KEYCTL_GET_PERSISTENT, getuid(), KEY_SPEC_SESSION_KEYRING, 0, 0);
        CHECK(p1 > 0 && p1 == p2, "the persistent keyring: %ld %ld", p1, p2);
        char d[32];
        snprintf(d, sizeof d, "_persistent.%d", (int)getuid());
        n = kc(KEYCTL_DESCRIBE, p1, (long)b, sizeof b, 0);
        CHECK(n > 0 && strstr(b, d), "its name: %.*s", (int)(n > 0 ? n : 0), b);
        const char *l = proc_key(p1);
        CHECK(*l && (strstr(l, " 3d ") || strstr(l, " 2d ")) && strstr(l, "    -1 keyring"), "kept three days: %s", l);
        CHECK(kc(KEYCTL_UNLINK, p1, KEY_SPEC_SESSION_KEYRING, 0, 0) == 0, "unlinked from the session");
    }

    /* revoke, invalidate, timeout */
    long rv = add_key("user", "kt:rev", "r", 1, KEY_SPEC_SESSION_KEYRING);
    CHECK(kc(KEYCTL_REVOKE, rv, 0, 0, 0) == 0, "revoke");
    errno = 0;
    CHECK(kc(KEYCTL_READ, rv, (long)b, sizeof b, 0) < 0 && errno == EKEYREVOKED, "read revoked");
    long iv = add_key("user", "kt:inv", "i", 1, KEY_SPEC_SESSION_KEYRING);
    CHECK(kc(KEYCTL_INVALIDATE, iv, 0, 0, 0) == 0, "invalidate");
    errno = 0;
    CHECK(kc(KEYCTL_READ, iv, (long)b, sizeof b, 0) < 0 && (errno == ENOKEY || errno == EACCES), "read invalidated"); /* (Linux: EACCES, unlinked so no longer possessed, until collected) */
    long to = add_key("user", "kt:to", "t", 1, KEY_SPEC_SESSION_KEYRING);
    CHECK(kc(KEYCTL_SET_TIMEOUT, to, 1, 0, 0) == 0, "set timeout");
    sleep(2);
    errno = 0;
    CHECK(kc(KEYCTL_READ, to, (long)b, sizeof b, 0) < 0 && errno == EKEYEXPIRED, "read expired");

    /* another uid, in a session of its own: root's key refused, a quota */
    if (getuid() == 0) {
        pid = fork();
        if (pid == 0) {
            if (setgid(65534) < 0 || setuid(65534) < 0)
                _exit(1);
            if (kc(KEYCTL_JOIN_SESSION_KEYRING, 0, 0, 0, 0) < 0)
                _exit(2);
            errno = 0;
            if (!(kc(KEYCTL_READ, k, (long)b, sizeof b, 0) < 0 && errno == EACCES))
                _exit(3);
            if (*proc_key(k))
                _exit(5);               /* not viewable: not listed */
            errno = 0;
            if (!(kc(KEYCTL_GET_PERSISTENT, 0, KEY_SPEC_SESSION_KEYRING, 0, 0) < 0 && errno == EPERM))
                _exit(6);               /* root's persistent keyring */
            int i;
            for (i = 0; i < 300; i++) {
                char d[32];
                snprintf(d, sizeof d, "q%d", i);
                if (add_key("user", d, "x", 1, KEY_SPEC_SESSION_KEYRING) < 0)
                    break;
            }
            _exit(i < 300 && errno == EDQUOT && i > 150 ? 0 : 4);
        }
        st = status(pid);
        CHECK(st == 0, "another uid: root's key, quota (%d)", st);
    }

    /* the quotas are sysctls root sets, and they hold (LTP's keyctl02
       raises root_maxkeys): maxkeys 20, a uid stops there */
    if (getuid() == 0) {
        FILE *f = fopen("/proc/sys/kernel/keys/maxkeys", "r+");
        int old = 0;
        CHECK(f && fscanf(f, "%d", &old) == 1 && old == 200, "maxkeys readable (%d)", old);
        if (f)
            fclose(f);
        f = fopen("/proc/sys/kernel/keys/maxkeys", "w");
        CHECK(f && fprintf(f, "20\n") > 0 && fclose(f) == 0, "maxkeys set");
        f = fopen("/proc/sys/kernel/keys/root_maxkeys", "w");
        CHECK(f && fprintf(f, "2000000\n") > 0 && fclose(f) == 0, "root_maxkeys set");
        pid = fork();
        if (pid == 0) {
            if (setgid(65533) < 0 || setuid(65533) < 0)
                _exit(1);
            if (kc(KEYCTL_JOIN_SESSION_KEYRING, 0, 0, 0, 0) < 0)
                _exit(2);
            int i;
            for (i = 0; i < 50; i++) {
                char d[32];
                snprintf(d, sizeof d, "m%d", i);
                if (add_key("user", d, "x", 1, KEY_SPEC_SESSION_KEYRING) < 0)
                    break;
            }
            _exit(i < 20 && i > 10 && errno == EDQUOT ? 0 : 4);
        }
        st = status(pid);
        CHECK(st == 0, "maxkeys 20 holds (%d)", st);
        f = fopen("/proc/sys/kernel/keys/maxkeys", "w");
        CHECK(f && fprintf(f, "200\n") > 0 && fclose(f) == 0, "maxkeys back");
        f = fopen("/proc/sys/kernel/keys/root_maxkeys", "w");
        fprintf(f, "1000000\n");
        fclose(f);
    }

    /* with callout info and no way to make it (no /sbin/request-key here):
       ENOKEY, and a negative key left in the destination: reading it,
       finding it, searching for it ENOKEY (LTP's keyctl07); none made
       without callout info */
    {
        errno = 0;
        long r = syscall(SYS_request_key, "user", "kt:neg", "callout", KEY_SPEC_SESSION_KEYRING);
        CHECK(r < 0 && (errno == ENOKEY || errno == ENOENT), "request_key with callout: %ld", r);
        int32_t ids[64];
        long n = kc(KEYCTL_READ, ses, (long)ids, sizeof ids, 0);
        int32_t neg = 0;
        char desc[128];
        for (long i = 0; i < n / 4 && i < 64; i++)
            if (kc(KEYCTL_DESCRIBE, ids[i], (long)desc, sizeof desc, 0) > 0 && strstr(desc, ";kt:neg"))
                neg = ids[i];
        CHECK(neg > 0, "the negative key linked in the session keyring");
        char b[16];
        errno = 0;
        CHECK(neg <= 0 || (kc(KEYCTL_READ, neg, (long)b, sizeof b, 0) < 0 && errno == ENOKEY), "reading a negative key: ENOKEY");
        errno = 0;
        CHECK(request_key("user", "kt:neg", 0) < 0 && errno == ENOKEY, "finding a negative key: ENOKEY");
        errno = 0;
        CHECK(kc(KEYCTL_SEARCH, ses, (long)"user", (long)"kt:neg", 0) < 0 && errno == ENOKEY, "searching: ENOKEY");
        CHECK(add_key("user", "kt:neg", "v", 1, KEY_SPEC_SESSION_KEYRING) > 0 && request_key("user", "kt:neg", 0) > 0,
              "add_key replaces a negative key");
        n = kc(KEYCTL_READ, ses, (long)ids, sizeof ids, 0);
        int none = 1;
        for (long i = 0; i < n / 4 && i < 64; i++)
            if (kc(KEYCTL_DESCRIBE, ids[i], (long)desc, sizeof desc, 0) > 0 && strstr(desc, ";kt:nocall"))
                none = 0;
        request_key("user", "kt:nocall", 0);
        n = kc(KEYCTL_READ, ses, (long)ids, sizeof ids, 0);
        for (long i = 0; i < n / 4 && i < 64; i++)
            if (kc(KEYCTL_DESCRIBE, ids[i], (long)desc, sizeof desc, 0) > 0 && strstr(desc, ";kt:nocall"))
                none = 0;
        CHECK(none, "no callout info: no negative key made");
    }

    /* KEYCTL_RESTRICT_KEYRING with no type: reject all links from now on
       (LTP's keyctl22); twice: EEXIST; by a key type: not offered */
    {
        long rr = add_key("keyring", "kt:rej", 0, 0, KEY_SPEC_SESSION_KEYRING);
        long uk = add_key("user", "kt:forrej", "p", 1, KEY_SPEC_SESSION_KEYRING);
        CHECK(rr > 0 && uk > 0, "restrict: setup");
        long before = add_key("user", "kt:in", "p", 1, rr);
        CHECK(kc(29, rr, 0, 0, 0) == 0, "KEYCTL_RESTRICT_KEYRING reject-all");
        errno = 0;
        CHECK(kc(29, rr, 0, 0, 0) == -1 && errno == EEXIST, "restricted twice: EEXIST");
        errno = 0;
        CHECK(kc(KEYCTL_LINK, uk, rr, 0, 0) == -1 && errno == EPERM, "link into it: EPERM");
        errno = 0;
        CHECK(add_key("user", "kt:new", "p", 1, rr) == -1 && errno == EPERM, "add_key into it: EPERM");
        CHECK(add_key("user", "kt:in", "q", 1, rr) == before, "a key in it still updated");
        errno = 0;
        CHECK(kc(29, uk, 0, 0, 0) == -1 && errno == ENOTDIR, "restricting a user key: ENOTDIR");
        errno = 0;
        CHECK(kc(29, ses, (long)"asymmetric", (long)"builtin_trusted", 0) == -1 && errno == EOPNOTSUPP,
              "a restriction by key type: EOPNOTSUPP");
    }

    CHECK(kc(KEYCTL_CLEAR, ses, 0, 0, 0) == 0, "clear");
    CHECK(kc(KEYCTL_READ, ses, 0, 0, 0) == 0, "cleared");
    if (!fails)
        printf("keystest: ok\n");
    return fails != 0;
}

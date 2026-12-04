/* Rainyday: Landlock (ticket 0069). A child sandboxes itself and tries
   what it was and was not given: reading and writing beneath a read-only
   and a read-write directory, listing "/", making, removing, truncating
   (path, O_TRUNC, ftruncate), executing, renames and links between
   directories (EACCES where a right is missing, EXDEV where only refer is),
   TCP bind and connect by port, a second layer taking more away, its
   children sandboxed too, rules added after restrict_self changing nothing,
   and no reaching into its unsandboxed parent (process_vm_readv). The
   syscalls' own errors: the ABI version, ENOMSG, EINVAL, EBADFD, E2BIG.
   Runs on Linux the same (ABI 4 or later). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <netinet/in.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <linux/landlock.h>

#define A(x) LANDLOCK_ACCESS_FS_##x
#define FS_ABI3 (A(EXECUTE) | A(WRITE_FILE) | A(READ_FILE) | A(READ_DIR) | A(REMOVE_DIR) | A(REMOVE_FILE) | \
                 A(MAKE_CHAR) | A(MAKE_DIR) | A(MAKE_REG) | A(MAKE_SOCK) | A(MAKE_FIFO) | A(MAKE_BLOCK) | \
                 A(MAKE_SYM) | A(REFER) | A(TRUNCATE))
#define D "/tmp/ll"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("landlocktest: FAILED: " __VA_ARGS__); printf("\n"); fflush(stdout); fails++; } } while (0)
/* r is -1 with errno e */
#define DENIED(r, e, what) CHECK((r) < 0 && errno == (e), "%s: %ld (%s), not %s", what, (long)(r), \
                                  (r) < 0 ? strerror(errno) : "allowed", strerror(e))
#define OK(r, what) CHECK((r) >= 0, "%s: %s", what, strerror(errno))

static int create_ruleset(struct landlock_ruleset_attr *a, size_t n, unsigned f)
{ return (int)syscall(SYS_landlock_create_ruleset, a, n, f); }
static int add_rule(int rs, int type, void *a, unsigned f) { return (int)syscall(SYS_landlock_add_rule, rs, type, a, f); }
static int restrict_self(int rs, unsigned f) { return (int)syscall(SYS_landlock_restrict_self, rs, f); }

static int path_rule(int rs, const char *path, __u64 allowed)
{
    struct landlock_path_beneath_attr pb = { .allowed_access = allowed };
    pb.parent_fd = open(path, O_PATH | O_CLOEXEC);
    if (pb.parent_fd < 0)
        return -1;
    int r = add_rule(rs, LANDLOCK_RULE_PATH_BENEATH, &pb, 0);
    close(pb.parent_fd);
    return r;
}

static int port_rule(int rs, __u64 port, __u64 allowed)
{
    struct landlock_net_port_attr np = { .allowed_access = allowed, .port = port };
    return add_rule(rs, LANDLOCK_RULE_NET_PORT, &np, 0);
}

static void put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0 || write(fd, text, strlen(text)) < 0) {
        printf("landlocktest: cannot make %s: %s\n", path, strerror(errno));
        exit(1);
    }
    close(fd);
}

static void copy(const char *from, const char *to)
{
    int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char buf[65536];
    long n;
    while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, n) != n)
            break;
    close(in);
    close(out);
}

static int tcp(int bind_port, int connect_port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int r;
    if (bind_port) {
        a.sin_port = htons(bind_port);
        r = bind(s, (struct sockaddr *)&a, sizeof a);
        if (r == 0)
            r = listen(s, 1);
    } else {
        a.sin_port = htons(connect_port);
        r = connect(s, (struct sockaddr *)&a, sizeof a);
    }
    int e = errno;
    if (r < 0) {
        close(s);
        errno = e;
        return -1;
    }
    return s;
}

/* loopback up (a bare test VM has it down; on Linux already up) */
static void lo_up(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof r);
    strcpy(r.ifr_name, "lo");
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && !(r.ifr_flags & IFF_UP)) {
        r.ifr_flags |= IFF_UP;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
}

static int status(pid_t pid)
{
    int ws;
    waitpid(pid, &ws, 0);
    return WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "exit42") == 0)
        return 42;
    int abi = create_ruleset(0, 0, LANDLOCK_CREATE_RULESET_VERSION);
    CHECK(abi >= 4, "ABI version %d (%s)", abi, abi < 0 ? strerror(errno) : "");
    if (abi < 1)
        return 1;
    DENIED(create_ruleset(0, 8, LANDLOCK_CREATE_RULESET_VERSION), EINVAL, "VERSION with an attr size");
    struct landlock_ruleset_attr none = { 0 };
    DENIED(create_ruleset(&none, sizeof none, 0), ENOMSG, "an empty ruleset");
    struct landlock_ruleset_attr bad = { .handled_access_fs = 1ull << 60 };
    DENIED(create_ruleset(&bad, sizeof bad, 0), EINVAL, "an unknown right");
    struct { struct landlock_ruleset_attr a; __u64 extra; } big = { { .handled_access_fs = A(READ_FILE) }, 1 };
    DENIED(create_ruleset(&big.a, sizeof big, 0), E2BIG, "a larger attr with its tail set");

    /* the tree: ro, rw, rw2 (no refer), wo (read and write, no truncate), one (a file) */
    mkdir(D, 0755);
    const char *dirs[] = { D "/ro", D "/rw", D "/rw/sub", D "/rw2", D "/wo" };
    for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; i++)
        mkdir(dirs[i], 0755);
    put(D "/ro/f", "ro");
    put(D "/rw/f", "rw");
    put(D "/rw/mv", "mv");
    put(D "/rw/mv2", "mv2");
    put(D "/rw/mv3", "mv3");
    put(D "/wo/f", "wo");
    put(D "/one", "one");
    copy("/proc/self/exe", D "/rw/prog");
    copy("/proc/self/exe", D "/ro/prog");
    unlink(D "/rw/new");
    unlink(D "/rw/sub/mv");
    unlink(D "/rw/mv-renamed");
    unlink(D "/rw/sub/ln");
    rmdir(D "/rw/d");

    lo_up();
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        /* rules on a ruleset: what may and may not be said */
        struct landlock_ruleset_attr ra = { .handled_access_fs = FS_ABI3 };
        if (abi >= 4)
            ra.handled_access_net = LANDLOCK_ACCESS_NET_BIND_TCP | LANDLOCK_ACCESS_NET_CONNECT_TCP;
        int rs = create_ruleset(&ra, sizeof ra, 0);
        OK(rs, "create_ruleset");
        OK(path_rule(rs, D "/ro", A(READ_FILE) | A(READ_DIR)), "rule ro");
        OK(path_rule(rs, D "/rw", FS_ABI3), "rule rw");
        OK(path_rule(rs, D "/rw2", FS_ABI3 & ~A(REFER)), "rule rw2");
        OK(path_rule(rs, D "/wo", A(READ_FILE) | A(WRITE_FILE)), "rule wo");
        OK(path_rule(rs, D "/one", A(READ_FILE)), "rule on a file");
        DENIED(path_rule(rs, D "/one", A(READ_DIR)), EINVAL, "a directory right on a file");
        struct landlock_ruleset_attr ro = { .handled_access_fs = A(READ_FILE) };
        int small = create_ruleset(&ro, sizeof ro, 0);
        DENIED(path_rule(small, D "/rw", A(WRITE_FILE)), EINVAL, "a right the ruleset does not handle");
        DENIED(path_rule(small, D "/rw", 0), ENOMSG, "a rule with no rights");
        if (abi >= 4) {
            OK(port_rule(rs, 7101, LANDLOCK_ACCESS_NET_BIND_TCP | LANDLOCK_ACCESS_NET_CONNECT_TCP), "port rule");
            DENIED(port_rule(rs, 70000, LANDLOCK_ACCESS_NET_BIND_TCP), EINVAL, "port 70000");
        }
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        DENIED(restrict_self(0, 0), EBADFD, "restrict_self on stdin");
        DENIED(restrict_self(1000, 0), EBADF, "restrict_self on no descriptor");
        OK(restrict_self(rs, 0), "restrict_self");
        OK(path_rule(rs, "/", FS_ABI3), "a rule after restrict_self");   /* (changes nothing) */

        /* files and directories */
        char b[8];
        int fd = open(D "/ro/f", O_RDONLY);
        CHECK(fd >= 0 && read(fd, b, sizeof b) == 2, "read ro/f: %s", strerror(errno));
        close(fd);
        DENIED(open(D "/ro/f", O_WRONLY), EACCES, "write ro/f");
        OK(fd = open(D "/rw/f", O_RDWR), "read-write rw/f");
        close(fd);
        OK(fd = open(D "/ro", O_RDONLY | O_DIRECTORY), "list ro");
        close(fd);
        DENIED(open("/", O_RDONLY | O_DIRECTORY), EACCES, "list /");
        DENIED(open("/proc/self/status", O_RDONLY), EACCES, "read /proc/self/status");
        OK(fd = open(D "/one", O_RDONLY), "read a file with its own rule");
        close(fd);
        DENIED(open(D "/ro/new", O_WRONLY | O_CREAT, 0644), EACCES, "create in ro");
        OK(fd = open(D "/rw/new", O_WRONLY | O_CREAT, 0644), "create in rw");
        close(fd);
        DENIED(mkdir(D "/ro/d", 0755), EACCES, "mkdir in ro");
        OK(mkdir(D "/rw/d", 0755), "mkdir in rw");
        DENIED(mkfifo(D "/ro/p", 0644), EACCES, "mkfifo in ro");
        DENIED(symlink("f", D "/ro/l"), EACCES, "symlink in ro");
        DENIED(unlink(D "/ro/f"), EACCES, "unlink in ro");
        OK(unlink(D "/rw/new"), "unlink in rw");
        DENIED(rmdir(D "/ro"), EACCES, "rmdir ro (its parent unhandled-for)");
        OK(rmdir(D "/rw/d"), "rmdir in rw");

        /* truncate */
        DENIED(truncate(D "/ro/f", 0), EACCES, "truncate ro/f");
        DENIED(truncate(D "/wo/f", 0), EACCES, "truncate wo/f");
        DENIED(open(D "/wo/f", O_WRONLY | O_TRUNC), EACCES, "O_TRUNC wo/f");
        OK(fd = open(D "/wo/f", O_WRONLY), "write wo/f");
        DENIED(ftruncate(fd, 0), EACCES, "ftruncate wo/f");
        close(fd);
        OK(fd = open(D "/rw/f", O_WRONLY | O_TRUNC), "O_TRUNC rw/f");
        OK(ftruncate(fd, 1), "ftruncate rw/f");
        close(fd);

        /* moves */
        OK(rename(D "/rw/mv", D "/rw/mv-renamed"), "rename within rw");
        OK(rename(D "/rw/mv-renamed", D "/rw/sub/mv"), "rename into rw/sub");
        DENIED(rename(D "/rw/mv2", D "/ro/mv2"), EACCES, "rename into ro");
        DENIED(rename(D "/rw/mv2", D "/rw2/mv2"), EXDEV, "rename into rw2 (no refer)");
        DENIED(link(D "/rw/mv3", D "/rw2/ln"), EXDEV, "link into rw2 (no refer)");
        OK(link(D "/rw/mv3", D "/rw/sub/ln"), "link into rw/sub");
        DENIED(rename(D "/ro/f", D "/rw/f-from-ro"), EACCES, "rename out of ro");

        /* exec */
        pid_t g = fork();
        if (g == 0) {
            execl(D "/ro/prog", "prog", "exit42", (char *)0);
            _exit(errno == EACCES ? 7 : 8);
        }
        CHECK(status(g) == 7, "exec in ro: not EACCES");
        g = fork();
        if (g == 0) {
            execl(D "/rw/prog", "prog", "exit42", (char *)0);
            _exit(9);
        }
        CHECK(status(g) == 42, "exec in rw: did not run");

        /* the network */
        if (abi >= 4) {
            int l = tcp(7101, 0);
            OK(l, "bind 7101");
            int c = tcp(0, 7101);
            OK(c, "connect 7101");
            close(c);
            close(l);
            DENIED(tcp(7102, 0), EACCES, "bind 7102");
            DENIED(tcp(0, 7103), EACCES, "connect 7103");
            int u = socket(AF_INET, SOCK_DGRAM, 0);     /* (UDP: not Landlock's) */
            struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7104),
                                     .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
            OK(bind(u, (struct sockaddr *)&a, sizeof a), "bind UDP 7104");
            close(u);
        }

        /* the parent, outside the sandbox: out of reach */
        char pv[8];
        struct iovec li = { pv, sizeof pv }, ri = { (void *)&parent, sizeof pv };
        DENIED(process_vm_readv(parent, &li, 1, &ri, 1, 0), EPERM, "process_vm_readv the parent");

        /* a child: sandboxed as well */
        g = fork();
        if (g == 0)
            _exit(open("/", O_RDONLY | O_DIRECTORY) < 0 && errno == EACCES ? 0 : 1);
        CHECK(status(g) == 0, "a child: / readable");

        /* a second layer: rw read-only now */
        struct landlock_ruleset_attr r2 = { .handled_access_fs = A(WRITE_FILE) };
        int rs2 = create_ruleset(&r2, sizeof r2, 0);
        OK(restrict_self(rs2, 0), "restrict_self again");
        DENIED(open(D "/rw/f", O_WRONLY), EACCES, "write rw/f under the second layer");
        OK(fd = open(D "/rw/f", O_RDONLY), "read rw/f under the second layer");
        close(fd);
        /* (16 layers at most) */
        int n = 2, r;
        while ((r = restrict_self(rs2, 0)) == 0 && n < 40)
            n++;
        CHECK(r < 0 && errno == E2BIG && n == 16, "layers: %d, then %s", n, strerror(errno));
        _exit(fails ? 1 : 0);
    }
    CHECK(status(pid) == 0, "the sandboxed child failed");
    struct stat st;
    CHECK(stat(D "/rw/sub/mv", &st) == 0 && stat(D "/ro/f", &st) == 0 && stat(D "/rw/mv2", &st) == 0,
          "the moves: not as expected");

    /* root, sandboxed without no_new_privs (as a daemon does itself): the
       mount tree cannot change (a bind mount would put /etc under a path
       the rules allow); a domain of TCP rules only leaves mounts alone and
       has no say in a rename across directories */
    pid = fork();
    if (pid == 0) {
        int bad = 0;
        if (getuid() != 0)
            _exit(0);                   /* (root only) */
        mkdir(D "/rw/sub/bind", 0755);
        struct landlock_ruleset_attr ra = { .handled_access_fs = FS_ABI3 };
        int rs = create_ruleset(&ra, sizeof ra, 0);
        if (rs < 0 || path_rule(rs, D "/rw", FS_ABI3) < 0 || path_rule(rs, "/", A(READ_DIR)) < 0)
            _exit(10);
        if (abi >= 4) {                 /* (first a TCP-only layer: renames across still go) */
            struct landlock_ruleset_attr na = { .handled_access_net = LANDLOCK_ACCESS_NET_BIND_TCP };
            int ns = create_ruleset(&na, sizeof na, 0);
            if (ns < 0 || restrict_self(ns, 0) < 0)
                _exit(11);
            if (mount("/etc", D "/rw/sub/bind", 0, MS_BIND, 0) != 0)
                bad |= 1;               /* (TCP rules only: mounts are not theirs) */
            else
                umount(D "/rw/sub/bind");
        }
        if (restrict_self(rs, 0) < 0)
            _exit(12);
        if (abi >= 4) {
            put(D "/rw/xmv", "x");
            if (rename(D "/rw/xmv", D "/rw/sub/xmv") != 0)
                bad |= 2;               /* (refer granted on both sides; the TCP layer has no say) */
            unlink(D "/rw/sub/xmv");
            unlink(D "/rw/xmv");
        }
        errno = 0;
        if (!(mount("/etc", D "/rw/sub/bind", 0, MS_BIND, 0) == -1 && errno == EPERM))
            bad |= 4;
        if (!(umount2("/proc", MNT_DETACH) == -1 && errno == EPERM))
            bad |= 8;
        if (!(mount(0, "/", 0, MS_REMOUNT | MS_BIND | MS_RDONLY, 0) == -1 && errno == EPERM))
            bad |= 16;
        if (!(syscall(SYS_pivot_root, D "/rw", D "/rw/sub") == -1 && errno == EPERM))
            bad |= 32;
        if (!(syscall(SYS_move_mount, AT_FDCWD, "/proc", AT_FDCWD, D "/rw/sub/bind", 0) == -1 && errno == EPERM))
            bad |= 64;
        int fd = open(D "/rw/sub/bind/passwd", O_RDONLY);
        if (fd >= 0)
            bad |= 128;                 /* (/etc's file under an allowed path) */
        _exit(bad);
    }
    {
        int st = status(pid);
        CHECK(st == 0, "a sandboxed root changing the mount tree, or a TCP-only layer in the way (status %d: "
              "1 bind under TCP rules, 2 rename across, 4 bind, 8 umount, 16 remount, 32 pivot_root, "
              "64 move_mount, 128 /etc reached)", st);
    }

    /* not root: no no_new_privs, no restrict_self */
    pid = fork();
    if (pid == 0) {
        if (getuid() == 0 && setuid(65534) < 0)
            _exit(3);
        struct landlock_ruleset_attr ra = { .handled_access_fs = A(READ_FILE) };
        int rs = create_ruleset(&ra, sizeof ra, 0);
        _exit(rs >= 0 && restrict_self(rs, 0) < 0 && errno == EPERM ? 0 : 1);
    }
    CHECK(status(pid) == 0, "restrict_self without no_new_privs: not EPERM");
    if (!fails)
        printf("landlocktest: ok\n");
    return fails != 0;
}

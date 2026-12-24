/* Rainyday: namespaces, as root. /proc/PID/ns/ names each one a process is
   in (readlink "uts:[N]", stat's inode N, all on one device); unshare and
   clone with CLONE_NEWUTS give a process its own host and domain names
   (not for a process without CAP_SYS_ADMIN), which its children share;
   setns with a descriptor of /proc/PID/ns/uts goes back, and that
   descriptor keeps a namespace whose processes are gone; NS_GET_NSTYPE.
   CLONE_NEWIPC: System V IPC objects and POSIX message queues of its own,
   the first namespace's unseen and untouched; leaving a namespace makes
   its SEM_UNDO adjustments there.
   CLONE_NEWNS: a copy of the mounts, the working directory kept in it; a
   mount made there is not seen outside, nor an unmount; setns into it
   (kept by a descriptor) lands at its root; not with CLONE_FS.
   The host's names are only changed inside a new namespace (checked
   first). Prints "nstest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <linux/capability.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <grp.h>
#include <stdlib.h>
#include <string.h>
#include <mqueue.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netpacket/packet.h>
#include <sys/un.h>
#include <sys/ipc.h>
#include <sys/mount.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#define NS_GET_NSTYPE 0xb703

/* (s390x: the stack comes first) */
#ifdef __s390x__
#define CLONE_RAW(flags, ptid) syscall(SYS_clone, 0, flags, ptid, 0, 0)
#else
#define CLONE_RAW(flags, ptid) syscall(SYS_clone, flags, 0, ptid, 0, 0)
#endif

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("nstest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

static uint64_t ns_ino(const char *which)
{
    char path[64];
    struct stat st;
    snprintf(path, sizeof path, "/proc/self/ns/%s", which);
    return stat(path, &st) == 0 ? (uint64_t)st.st_ino : 0;
}

static int run(int (*fn)(void *), void *arg)
{
    pid_t pid = fork();
    if (pid == 0)
        _exit(fn(arg));
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
}

static char host[65];
static uint64_t uts0;

/* in a new namespace for sure: then a name of its own */
static int own_name(const char *name)
{
    if (ns_ino("uts") == uts0 || ns_ino("uts") == 0)
        return -1;
    return sethostname(name, strlen(name));
}

static int unshared(void *arg)
{
    (void)arg;
    if (unshare(CLONE_NEWUTS) < 0)
        return 1;
    if (own_name("inner") < 0 || setdomainname("dom", 3) < 0)
        return 2;
    struct utsname u;
    if (uname(&u) < 0 || strcmp(u.nodename, "inner") != 0 || strcmp(u.domainname, "dom") != 0)
        return 3;
    char buf[80] = "";
    int fd = open("/proc/sys/kernel/hostname", O_RDONLY);
    if (fd < 0 || read(fd, buf, sizeof buf) <= 0 || strncmp(buf, "inner\n", 6) != 0)
        return 4;
    close(fd);
    /* a child shares it */
    uint64_t mine = ns_ino("uts");
    pid_t c = fork();
    if (c == 0) {
        char h[65];
        _exit(ns_ino("uts") == mine && gethostname(h, sizeof h) == 0 && strcmp(h, "inner") == 0 ? 0 : 1);
    }
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
        return 5;
    /* back to the first one */
    fd = open("/proc/1/ns/uts", O_RDONLY);
    if (fd < 0)
        return 6;
    if (ioctl(fd, NS_GET_NSTYPE) != CLONE_NEWUTS)
        return 7;
    if (setns(fd, CLONE_NEWIPC) != -1 || errno != EINVAL)
        return 8;
    if (setns(fd, CLONE_NEWUTS) < 0 || ns_ino("uts") != uts0)
        return 9;
    char h[65];
    if (gethostname(h, sizeof h) < 0 || strcmp(h, host) != 0)
        return 10;
    int nfd = open("/dev/null", O_RDONLY);
    if (setns(nfd, 0) != -1 || errno != EINVAL)
        return 11;
    return 0;
}

static int user_may_not(void *arg)
{
    (void)arg;
    if (setgid(1000) || setuid(1000))
        return 1;
    if (unshare(CLONE_NEWUTS) != -1 || errno != EPERM)
        return 2;
    int fd = open("/proc/self/ns/uts", O_RDONLY);
    if (fd < 0 || setns(fd, CLONE_NEWUTS) != -1 || errno != EPERM)
        return 3;
    return 0;
}

static key_t key;
static char mqname[32];

struct msgbuf_t { long type; char text[16]; };

/* in a new IPC namespace: none of the first one's things */
static int ipc_unshared(void *arg)
{
    int semid = *(int *)arg;
    /* +1 with SEM_UNDO, then leave: given back in the namespace left */
    struct sembuf op = { 0, 1, SEM_UNDO };
    if (semop(semid, &op, 1) < 0 || semctl(semid, 0, GETVAL) != 1)
        return 1;
    uint64_t before = ns_ino("ipc");
    if (unshare(CLONE_NEWIPC) < 0)
        return 2;
    if (ns_ino("ipc") == before)
        return 3;
    if (shmget(key, 0, 0) != -1 || errno != ENOENT)
        return 4;
    if (msgget(key, 0) != -1 || errno != ENOENT)
        return 5;
    if (semget(key, 0, 0) != -1 || errno != ENOENT)
        return 6;
    if (mq_open(mqname, O_RDONLY) != (mqd_t)-1 || errno != ENOENT)
        return 7;
    /* its own, by the same names */
    int q = msgget(key, IPC_CREAT | 0600);
    struct msgbuf_t m = { 1, "inner" };
    if (q < 0 || msgsnd(q, &m, sizeof m.text, 0) < 0)
        return 8;
    int shm = shmget(key, 4096, IPC_CREAT | 0600);
    char *mem = shm >= 0 ? shmat(shm, 0, 0) : (char *)-1;
    if (mem == (char *)-1)
        return 9;
    strcpy(mem, "inner");
    struct mq_attr a = { 0, 4, 32, 0, { 0 } };
    mqd_t mq = mq_open(mqname, O_RDWR | O_CREAT, 0600, &a);
    if (mq == (mqd_t)-1 || mq_send(mq, "inner", 6, 0) < 0)
        return 10;
    /* back to the first: its things as they were */
    int fd = open("/proc/1/ns/ipc", O_RDONLY);
    if (fd < 0 || setns(fd, CLONE_NEWIPC) < 0 || ns_ino("ipc") != before)
        return 11;
    int q0 = msgget(key, 0);
    struct msqid_ds qs;
    if (q0 < 0 || msgctl(q0, IPC_STAT, &qs) < 0 || qs.msg_qnum != 0)
        return 12;
    mqd_t mq0 = mq_open(mqname, O_RDONLY);
    struct mq_attr a0;
    if (mq0 == (mqd_t)-1 || mq_getattr(mq0, &a0) < 0 || a0.mq_curmsgs != 0)
        return 13;
    return 0;                           /* (its own namespace ends with it) */
}

static int ipc_cloned(void *arg)
{
    (void)arg;
    return shmget(key, 0, 0) == -1 && errno == ENOENT && msgget(key, 0) == -1 ? 0 : 1;
}

static void ipc_part(void)
{
    key = (key_t)(0x6e730000 + getpid());
    snprintf(mqname, sizeof mqname, "/nstest.%d", getpid());
    int q = msgget(key, IPC_CREAT | 0600);
    int shm = shmget(key, 4096, IPC_CREAT | 0600);
    int sem = semget(key, 1, IPC_CREAT | 0600);
    struct mq_attr a = { 0, 4, 32, 0, { 0 } };
    mqd_t mq = mq_open(mqname, O_RDWR | O_CREAT, 0600, &a);
    check("ipc things", q >= 0 && shm >= 0 && sem >= 0 && mq != (mqd_t)-1);
    char *mem = shmat(shm, 0, 0);
    check("shmat", mem != (char *)-1);
    strcpy(mem, "outer");

    int r = run(ipc_unshared, &sem);
    if (r)
        printf("nstest: ipc step %d\n", r);
    check("ipc unshare", r == 0);
    check("undone when it left", semctl(sem, 0, GETVAL) == 0);
    struct msqid_ds qs;
    check("queue untouched", msgctl(q, IPC_STAT, &qs) == 0 && qs.msg_qnum == 0);
    check("segment untouched", strcmp(mem, "outer") == 0);
    struct mq_attr a0;
    check("mqueue untouched", mq_getattr(mq, &a0) == 0 && a0.mq_curmsgs == 0);

    pid_t c = (pid_t)CLONE_RAW(CLONE_NEWIPC | SIGCHLD, 0);
    if (c == 0)
        _exit(ipc_cloned(0));
    int st;
    waitpid(c, &st, 0);
    check("ipc clone", c > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    shmdt(mem);
    shmctl(shm, IPC_RMID, 0);
    msgctl(q, IPC_RMID, 0);
    semctl(sem, 0, IPC_RMID);
    mq_close(mq);
    mq_unlink(mqname);
}

/* ---- mount namespaces ---- */
static char mdir[64];
static uint64_t mnt0;

static int mounted_at(const char *path)
{
    FILE *f = fopen("/proc/self/mountinfo", "r");
    char l[512], point[256];
    int found = 0;
    while (f && fgets(l, sizeof l, f))
        if (sscanf(l, "%*d %*d %*s %*s %255s", point) == 1 && strcmp(point, path) == 0)
            found = 1;
    if (f)
        fclose(f);
    return found;
}

/* in a namespace of its own: a tmpfs on mdir; then waits for the parent */
static int mnt_unshared(void *arg)
{
    int *pfd = arg;
    char cwd[256], inside[96];
    snprintf(inside, sizeof inside, "%s/inside", mdir);
    if (chdir("/tmp") < 0 || unshare(CLONE_NEWNS) < 0)
        return 1;
    if (ns_ino("mnt") == mnt0 || ns_ino("mnt") == 0)
        return 2;
    if (mount(0, "/", 0, MS_REC | MS_PRIVATE, 0) < 0)
        return 3;
    if (!getcwd(cwd, sizeof cwd) || strcmp(cwd, "/tmp") != 0)
        return 4;                       /* the working directory, in the copy */
    if (mount("tmpfs", mdir, "tmpfs", 0, 0) < 0)
        return 5;
    int fd = open(inside, O_WRONLY | O_CREAT, 0644);
    if (fd < 0)
        return 6;
    close(fd);
    if (!mounted_at(mdir))
        return 7;
    if (umount2("/proc", MNT_DETACH) < 0 || access("/proc/self/stat", F_OK) == 0)
        return 8;                       /* (here only) */
    char x = 0;
    if (write(pfd[1], &x, 1) != 1 || read(pfd[0], &x, 1) != 1)
        return 9;
    return 0;
}

static void mnt_part(void)
{
    mnt0 = ns_ino("mnt");
    snprintf(mdir, sizeof mdir, "/tmp/nstest-mnt.%d", getpid());
    check("mnt dir", mkdir(mdir, 0755) == 0);
    char inside[96];
    snprintf(inside, sizeof inside, "%s/inside", mdir);
    int up[2], down[2];
    check("mnt pipes", pipe(up) == 0 && pipe(down) == 0);
    pid_t c = fork();
    if (c == 0) {
        int ends[2] = { down[0], up[1] };
        _exit(mnt_unshared(ends));
    }
    char x;
    int kept = -1;
    if (read(up[0], &x, 1) == 1) {
        check("not seen outside", access(inside, F_OK) == -1 && errno == ENOENT && !mounted_at(mdir));
        check("unmount not seen outside", access("/proc/self/stat", F_OK) == 0);
        char path[64];
        snprintf(path, sizeof path, "/proc/%d/ns/mnt", c);
        kept = open(path, O_RDONLY);
        check("mnt ns file", kept >= 0);
    }
    check("mnt child told", write(down[1], &x, 1) == 1);
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
        printf("nstest: mnt step %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    check("mnt unshare", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    pid_t t = fork();
    if (t == 0) {
        char cwd[256];
        if (chdir("/tmp") < 0 || setns(kept, CLONE_NEWNS) < 0)
            _exit(1);
        _exit(access(inside, F_OK) == 0 && getcwd(cwd, sizeof cwd) && strcmp(cwd, "/") == 0 ? 0 : 2);
    }
    waitpid(t, &st, 0);
    check("setns mnt", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    if (kept >= 0)
        close(kept);
    check("not with CLONE_FS", CLONE_RAW(CLONE_NEWNS | CLONE_FS | SIGCHLD, 0) == -1 &&
                               errno == EINVAL);
    check("mnt dir goes", rmdir(mdir) == 0);
    close(up[0]), close(up[1]), close(down[0]), close(down[1]);
}

/* a network namespace (systemd's PrivateNetwork=): a loopback, down, and
   nothing else; its ports and abstract names its own */
static int udp_on(int port)
{
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (u < 0 || bind(u, (struct sockaddr *)&a, sizeof a) < 0) {
        if (u >= 0)
            close(u);
        return -1;
    }
    return u;
}

static int abstract_on(const char *name)
{
    int u = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    memcpy(a.sun_path + 1, name, strlen(name));
    if (u < 0 || bind(u, (struct sockaddr *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + strlen(name)) < 0) {
        if (u >= 0)
            close(u);
        return -1;
    }
    return u;
}

/* RTM_GETNSID (systemd asks): NETNSA_NSID, not assigned (-1) */
static int nsid_query(void)
{
    int s = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, 0);
    struct { uint32_t len; uint16_t type, flags; uint32_t seq, pid; uint8_t fam[4]; } q =
        { sizeof q, 90, 1, 7, 0, { 0 } };
    if (s < 0 || send(s, &q, sizeof q, 0) != sizeof q)
        return -2;
    unsigned char r[256];
    long n = recv(s, r, sizeof r, 0);
    close(s);
    uint16_t type, alen, atype;
    int32_t v;
    if (n < 28)
        return -3;
    memcpy(&type, r + 4, 2);
    memcpy(&alen, r + 20, 2);
    memcpy(&atype, r + 22, 2);
    memcpy(&v, r + 24, 4);
    return type == 88 && alen == 8 && atype == 1 ? v : -4;
}

static void net_part(void)
{
    unsigned long long net0 = ns_ino("net");
    struct ifreq ifr = { .ifr_name = "lo" };
    int c = socket(AF_INET, SOCK_DGRAM, 0);
    ioctl(c, SIOCGIFFLAGS, &ifr);
    int lo_was_up = (ifr.ifr_flags & IFF_UP) != 0;
    ifr.ifr_flags |= IFF_UP;
    ioctl(c, SIOCSIFFLAGS, &ifr);
    close(c);
    int held = udp_on(5353), nm = abstract_on("nstest-net");
    check("outside: port and name", held >= 0 && nm >= 0);
    pid_t t = fork();
    if (t == 0) {
        if (unshare(CLONE_NEWNET) < 0)
            _exit(1);
        if (ns_ino("net") == net0)
            _exit(2);
        struct if_nameindex *ni = if_nameindex();
        int n = 0;
        for (struct if_nameindex *i = ni; i && i->if_index; i++, n++)
            if (strcmp(i->if_name, "lo") != 0)
                _exit(3);               /* (the devices stay outside) */
        if (n != 1)
            _exit(4);
        /* the outside's sockets are not listed here, nor its abstract names */
        char pb[8192];
        int pf = open("/proc/net/udp", O_RDONLY);
        ssize_t pn = pf >= 0 ? read(pf, pb, sizeof pb - 1) : -1;
        pb[pn > 0 ? pn : 0] = 0;
        if (pf >= 0)
            close(pf);
        if (pn < 0 || strstr(pb, ":14E9 "))
            _exit(12);                  /* (port 5353, held outside) */
        pf = open("/proc/net/unix", O_RDONLY);
        pn = pf >= 0 ? read(pf, pb, sizeof pb - 1) : -1;
        pb[pn > 0 ? pn : 0] = 0;
        if (pf >= 0)
            close(pf);
        if (pn < 0 || strstr(pb, "@nstest-net"))
            _exit(13);
        int tf = open("/dev/net/tun", O_RDWR);
        if (tf >= 0) {
            struct ifreq tr = { .ifr_name = "nstest%d" };
            tr.ifr_flags = 0x0002 | 0x1000;     /* IFF_TAP | IFF_NO_PI */
            if (ioctl(tf, _IOW('T', 202, int), &tr) != 0 || !if_nametoindex(tr.ifr_name))
                _exit(14);              /* (TUNSETIFF: a device of this namespace's, netnstest) */
            close(tf);
        }
        int s = socket(AF_INET, SOCK_DGRAM, 0);
        struct ifreq r = { .ifr_name = "lo" };
        if (ioctl(s, SIOCGIFFLAGS, &r) < 0 || (r.ifr_flags & IFF_UP))
            _exit(5);                   /* (down at first) */
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(5353),
                                  .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        if (sendto(s, "x", 1, 0, (struct sockaddr *)&to, sizeof to) != -1)
            _exit(6);
        r.ifr_flags |= IFF_UP;
        if (ioctl(s, SIOCSIFFLAGS, &r) < 0)
            _exit(7);
        int u = udp_on(5353);           /* (the outside's port: not this one's) */
        if (u < 0)
            _exit(8);
        if (sendto(s, "hi", 2, 0, (struct sockaddr *)&to, sizeof to) != 2)
            _exit(9);
        char b[4];
        if (recv(u, b, sizeof b, MSG_DONTWAIT) != 2)
            _exit(10);
        if (abstract_on("nstest-net") < 0)
            _exit(11);                  /* (its own abstract names) */
        _exit(0);
    }
    int st;
    waitpid(t, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st))
        printf("nstest: net child %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    check("net unshare", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("RTM_GETNSID: not assigned", nsid_query() == -1);
    /* a socket acts in its own namespace, whoever uses it: made outside,
       used from inside, it reaches the outside's loopback */
    int lis = udp_on(5354), old = socket(AF_INET, SOCK_DGRAM, 0);
    t = fork();
    if (t == 0) {
        if (unshare(CLONE_NEWNET) < 0)
            _exit(1);
        struct ifreq r = { .ifr_name = "lo" };
        if (ioctl(old, SIOCGIFFLAGS, &r) < 0 || !(r.ifr_flags & IFF_UP))
            _exit(2);                   /* (the outside's lo: up) */
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(5354),
                                  .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        _exit(sendto(old, "out", 3, 0, (struct sockaddr *)&to, sizeof to) == 3 ? 0 : 3);
    }
    waitpid(t, &st, 0);
    char got[8];
    int k = lis >= 0 ? (int)recv(lis, got, sizeof got, MSG_DONTWAIT) : -1;
    if (!WIFEXITED(st) || WEXITSTATUS(st) || k != 3)
        printf("nstest: socket's namespace child %d, got %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1, k);
    check("a socket's own namespace", WIFEXITED(st) && WEXITSTATUS(st) == 0 && k == 3);
    /* a packet socket in another namespace: none of the first's devices */
    int nic = 0;
    struct if_nameindex *all = if_nameindex();
    for (struct if_nameindex *i = all; i && i->if_index; i++)
        if (strcmp(i->if_name, "lo") != 0 && !nic)
            nic = (int)i->if_index;
    if (nic) {
        t = fork();
        if (t == 0) {
            if (unshare(CLONE_NEWNET) < 0)
                _exit(1);
            int ps = socket(AF_PACKET, SOCK_RAW, htons(0x88b5));
            if (ps < 0)
                _exit(2);
            struct sockaddr_ll ll = { .sll_family = AF_PACKET, .sll_protocol = htons(0x88b5),
                                      .sll_ifindex = nic, .sll_halen = 6 };
            if (bind(ps, (struct sockaddr *)&ll, sizeof ll) != -1 || errno != ENODEV)
                _exit(3);
            unsigned char frame[60] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
            if (sendto(ps, frame, sizeof frame, 0, (struct sockaddr *)&ll, sizeof ll) != -1 || errno != ENXIO)
                _exit(4);
            _exit(0);
        }
        waitpid(t, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st))
            printf("nstest: packet child %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
        check("no device from another namespace", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    } else {
        printf("nstest: (no NIC: the packet socket check skipped)\n");
    }
    close(lis);
    close(old);
    char b[4];
    check("nothing came out", held >= 0 && recv(held, b, sizeof b, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    close(held);
    close(nm);
    if (!lo_was_up) {
        c = socket(AF_INET, SOCK_DGRAM, 0);
        ioctl(c, SIOCGIFFLAGS, &ifr);
        ifr.ifr_flags &= ~IFF_UP;
        ioctl(c, SIOCSIFFLAGS, &ifr);
        close(c);
    }
}

/* a user namespace (systemd's PrivateUsers=): the same ids inside, a map written once */
static int put(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : -1;
    int e = errno;
    close(fd);
    errno = e;
    return r;
}

static void user_part(void)
{
    unsigned long long u0 = ns_ino("user");
    char t[128];
    int fd = open("/proc/self/uid_map", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, t, sizeof t - 1) : -1;
    t[n > 0 ? n : 0] = 0;
    if (fd >= 0)
        close(fd);
    check("first uid_map", strstr(t, "4294967295") != 0);
    close(open("/tmp/nsu-out", O_CREAT | O_WRONLY, 0644));
    close(open("/tmp/nsu-in", O_CREAT | O_WRONLY, 0644));
    int chown_ok = chown("/tmp/nsu-out", 1234, 1234) == 0 && chown("/tmp/nsu-in", 1000, 0) == 0;
    pid_t c = fork();
    if (c == 0) {
        if (unshare(CLONE_NEWUSER) < 0)
            _exit(1);
        if (ns_ino("user") == u0)
            _exit(2);
        if (getuid() != 65534 || getegid() != 65534)
            _exit(9);                   /* (no map yet: the overflow ids) */
        if (setresuid(0, 0, 0) != -1 || errno != EINVAL)
            _exit(13);                  /* (no map: no id to become, as Linux) */
        if (put("/proc/self/uid_map", "0 1000 1\n") != -1 || errno != EPERM)
            _exit(3);                   /* (translated: refused) */
        if (setgroups(0, 0) != -1 || errno != EPERM)
            _exit(11);                  /* (no gid_map yet: setgroups refused, as Linux) */
        if (put("/proc/self/setgroups", "deny") < 0)
            _exit(4);
        if (put("/proc/self/uid_map", "0 0 1\n1000 1000 1\n65534 65534 1\n") < 0 || put("/proc/self/gid_map", "0 0 1\n") < 0)
            _exit(5);                   /* (three lines: each 33 bytes once made) */
        if (setgroups(0, 0) != -1 || errno != EPERM)
            _exit(12);                  /* (setgroups "deny": enforced) */
        if (setresuid(-1, -1, 5) != -1 || errno != EINVAL || setresgid(-1, -1, 7) != -1 || errno != EINVAL)
            _exit(14);                  /* (ids the maps leave out: EINVAL) */
        if (put("/proc/self/uid_map", "0 0 1\n") != -1 || errno != EPERM)
            _exit(6);                   /* (once) */
        int f = open("/proc/self/uid_map", O_RDONLY);
        ssize_t k = f >= 0 ? read(f, t, sizeof t - 1) : -1;
        t[k > 0 ? k : 0] = 0;
        if (strstr(t, "1000       1000          1") == 0)
            _exit(7);
        struct stat so, si;
        if (stat("/tmp/nsu-out", &so) < 0 || so.st_uid != 65534 || so.st_gid != 65534 ||
            stat("/tmp/nsu-in", &si) < 0 || si.st_uid != 1000 || si.st_gid != 0)
            _exit(10);                  /* (outside the map: shown as the overflow ids) */
        _exit(getuid() == 0 ? 0 : 8);
    }
    int st;
    waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st))
        printf("nstest: user child %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    check("user unshare", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("chown for the map test", chown_ok);
    /* its owner joins a user namespace without CAP_SYS_ADMIN (as Linux:
       the owner holds every capability in it); nothing is mapped yet, so
       becoming root there is EINVAL. Another euid: EPERM */
    {
        int pp[2];
        if (pipe(pp) < 0)
            pp[0] = pp[1] = -1;
        pid_t holder = fork();
        if (holder == 0) {
            char x;
            close(pp[1]);
            if (unshare(CLONE_NEWUSER) < 0)
                _exit(1);
            if (read(pp[0], &x, 1) < 0)
                _exit(2);
            _exit(0);
        }
        close(pp[0]);
        usleep(200000);
        char path[64];
        snprintf(path, sizeof path, "/proc/%d/ns/user", (int)holder);
        pid_t j = fork();
        if (j == 0) {
            struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
            struct __user_cap_data_struct d[2];
            if (syscall(SYS_capget, &h, d) < 0)
                _exit(1);
            d[0].effective &= ~(1u << CAP_SYS_ADMIN);
            d[0].permitted &= ~(1u << CAP_SYS_ADMIN);
            if (syscall(SYS_capset, &h, d) < 0)
                _exit(2);
            int f = open(path, O_RDONLY);
            if (f < 0 || setns(f, CLONE_NEWUSER) < 0)
                _exit(3);
            if (setresgid(0, 0, 0) != -1 || errno != EINVAL)
                _exit(4);
            _exit(0);
        }
        int jst;
        waitpid(j, &jst, 0);
        if (!WIFEXITED(jst) || WEXITSTATUS(jst))
            printf("nstest: owner join step %d\n", WIFEXITED(jst) ? WEXITSTATUS(jst) : -1);
        check("the owner joins its user namespace", WIFEXITED(jst) && WEXITSTATUS(jst) == 0);
        j = fork();
        if (j == 0) {
            int f = open(path, O_RDONLY);
            if (f < 0 || setresuid(4321, 4321, 4321) < 0)
                _exit(1);
            _exit(setns(f, CLONE_NEWUSER) == -1 && errno == EPERM ? 0 : 2);
        }
        waitpid(j, &jst, 0);
        check("another euid may not", WIFEXITED(jst) && WEXITSTATUS(jst) == 0);
        close(pp[1]);
        waitpid(holder, 0, 0);
    }
    c = fork();
    if (c == 0) {                       /* without "deny": setgroups once the gid_map is there */
        if (unshare(CLONE_NEWUSER) < 0 || put("/proc/self/uid_map", "0 0 1\n") < 0 ||
            put("/proc/self/gid_map", "0 0 1\n") < 0)
            _exit(1);
        _exit(setgroups(0, 0) == 0 ? 0 : 2);
    }
    waitpid(c, &st, 0);
    check("setgroups allowed in a user namespace with a gid_map", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    unlink("/tmp/nsu-out");
    unlink("/tmp/nsu-in");
    c = fork();
    if (c == 0) {
        if (setuid(1000) < 0)
            _exit(1);
        _exit(unshare(CLONE_NEWUTS) == -1 && errno == EPERM &&
              unshare(CLONE_NEWUSER | CLONE_NEWNS) == -1 && errno == EPERM ? 0 : 2);
    }
    waitpid(c, &st, 0);
    /* (user, pid, net and ipc ones, as a sandbox: sandboxnstest, 0209) */
    check("not the other kinds for the unprivileged", WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main(void)
{
    if (geteuid() != 0) {
        printf("nstest: ok (not root: nothing to try)\n");
        return 0;
    }
    gethostname(host, sizeof host);
    uts0 = ns_ino("uts");
    check("uts inode", uts0 != 0);
    char link[64], want[64];
    ssize_t n = readlink("/proc/self/ns/uts", link, sizeof link - 1);
    link[n > 0 ? n : 0] = 0;
    snprintf(want, sizeof want, "uts:[%llu]", (unsigned long long)uts0);
    check("readlink", strcmp(link, want) == 0);
    struct stat a, b;
    check("one device", stat("/proc/self/ns/uts", &a) == 0 && stat("/proc/self/ns/ipc", &b) == 0 &&
                        a.st_dev == b.st_dev && a.st_ino != b.st_ino);
    const char *kinds[] = { "cgroup", "ipc", "mnt", "net", "pid", "pid_for_children", "time",
                            "time_for_children", "user", "uts" };
    for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        char p[64];
        snprintf(p, sizeof p, "/proc/self/ns/%s", kinds[i]);
        n = readlink(p, link, sizeof link - 1);
        link[n > 0 ? n : 0] = 0;
        const char *k = kinds[i];
        size_t kl = strncmp(k, "pid_for", 7) == 0 ? 3 : strncmp(k, "time_for", 8) == 0 ? 4 : strlen(k);
        if (n <= 0 || strncmp(link, k, kl) != 0 || link[kl] != ':') {
            printf("nstest: %s -> %s\n", p, link);
            check("a link for each", 0);
        }
    }

    int r = run(unshared, 0);
    if (r)
        printf("nstest: unshared step %d\n", r);
    check("unshare", r == 0);
    char h[65];
    check("the host's name stays", gethostname(h, sizeof h) == 0 && strcmp(h, host) == 0 && ns_ino("uts") == uts0);
    check("not for a user", run(user_may_not, 0) == 0);

    /* clone with CLONE_NEWUTS; its namespace kept by a descriptor */
    int pfd[2];
    check("pipe", pipe(pfd) == 0);
    pid_t c = (pid_t)CLONE_RAW(CLONE_NEWUTS | SIGCHLD, 0);
    if (c == 0) {
        close(pfd[1]);
        if (own_name("cloned") == 0) {
            char x;
            if (read(pfd[0], &x, 1) < 0)    /* until the parent has its namespace open */
                _exit(2);
            _exit(0);
        }
        _exit(1);
    }
    check("clone", c > 0);
    close(pfd[0]);
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/ns/uts", c);
    int kept = -1;
    for (int i = 0; i < 100 && kept < 0; i++) {   /* (once it has named itself) */
        int fd = open(path, O_RDONLY);
        struct stat s;
        if (fd >= 0 && fstat(fd, &s) == 0 && s.st_ino != uts0) {
            pid_t t = fork();
            if (t == 0) {
                char hh[65];
                _exit(setns(fd, CLONE_NEWUTS) == 0 && gethostname(hh, sizeof hh) == 0 &&
                      strcmp(hh, "cloned") == 0 ? 0 : 1);
            }
            int st;
            waitpid(t, &st, 0);
            if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
                kept = fd;
            else
                close(fd);
        } else if (fd >= 0) {
            close(fd);
        }
        if (kept < 0)
            usleep(10000);
    }
    check("named in its own", kept >= 0);
    close(pfd[1]);
    int st;
    waitpid(c, &st, 0);
    check("clone child", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    pid_t t = fork();
    if (t == 0) {
        char hh[65];
        _exit(setns(kept, CLONE_NEWUTS) == 0 && gethostname(hh, sizeof hh) == 0 && strcmp(hh, "cloned") == 0 ? 0 : 1);
    }
    waitpid(t, &st, 0);
    check("kept by its descriptor", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check("the host's name still", gethostname(h, sizeof h) == 0 && strcmp(h, host) == 0);

    ipc_part();
    mnt_part();
    net_part();
    user_part();

    /* statfs: a namespace file is nsfs; /proc is proc, and no other
       filesystem mounted is taken for nsfs (a RAM filesystem once shared
       the namespace files' st_dev, and /proc read as nsfs: systemd said
       "/proc/ is not mounted") */
    {
        struct statfs sf;
        check("a namespace file is nsfs", statfs("/proc/self/ns/user", &sf) == 0 && sf.f_type == 0x6e736673);
        check("/proc is proc", statfs("/proc/", &sf) == 0 && sf.f_type == 0x9fa0);
        FILE *m = fopen("/proc/self/mounts", "r");
        char l[512], where[256];
        int nsfs = 0;
        while (m && fgets(l, sizeof l, m))
            if (sscanf(l, "%*s %255s", where) == 1 && statfs(where, &sf) == 0 && sf.f_type == 0x6e736673) {
                printf("nstest: %s reads as nsfs\n", where);
                nsfs = 1;
            }
        if (m)
            fclose(m);
        check("no mount reads as nsfs", !nsfs);
    }

    if (!bad)
        printf("nstest: ok\n");
    return bad;
}

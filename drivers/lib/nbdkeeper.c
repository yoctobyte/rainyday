/* nbdkeeper: see nbdkeeper.h. Driver and keeper talk over a datagram
   socketpair: struct ask (with the disk's socket as SCM_RIGHTS for an
   attach), and for an attach an int back; for a TAP, struct tap_back
   (with the TAP's descriptor as SCM_RIGHTS). */
#define _GNU_SOURCE
#include "nbdkeeper.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/nbd.h>
#include <net/if.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#define MAX_NBD 16
#define TUNSETIFF_ 0x400454caUL         /* _IOW('T', 202, int) */
#define IFF_TAP_ 0x0002
#define IFF_NO_PI_ 0x1000
#define SIOCSIFHWADDR_ 0x8924

enum { ASK_ATTACH = 1, ASK_DETACH = 2, ASK_TAP = 3 };

struct ask {
    int32_t op, index;
    uint64_t bytes;
    uint32_t bsize;
    int32_t readonly;
    char name[16];                      /* (a TAP) */
    uint8_t mac[6];
};

struct tap_back {
    int32_t got;                        /* 0, or -errno */
    char name[16];
};

static int ctl = -1;                    /* the driver's end */

/* ---- the keeper ---- */

static struct slot {
    int fd;                             /* /dev/nbdN; -1: not ours */
    pthread_t t;
} slots[MAX_NBD];

static void *serve(void *arg)
{
    struct slot *s = arg;
    if (ioctl(s->fd, NBD_DO_IT) < 0 && errno != EINTR)
        fprintf(stderr, "nbdkeeper: nbd%d: NBD_DO_IT: %s\n", (int)(s - slots), strerror(errno));
    ioctl(s->fd, NBD_CLEAR_SOCK);
    return 0;
}

static int attach(int sock, const struct ask *a)
{
    if (!a->bsize || a->bytes % a->bsize)
        return -EINVAL;
    int err = -ENODEV;
    for (int i = 0; i < MAX_NBD; i++) {
        if (slots[i].fd >= 0)
            continue;
        char path[32];
        snprintf(path, sizeof path, "/dev/nbd%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            if (errno == ENOENT)
                break;
            err = -errno;
            continue;
        }
        if (ioctl(fd, NBD_SET_SOCK, (unsigned long)sock) < 0) {        /* (EBUSY: someone else's) */
            err = -errno;
            close(fd);
            continue;
        }
        if (ioctl(fd, NBD_SET_BLKSIZE, (unsigned long)a->bsize) < 0
            || ioctl(fd, NBD_SET_SIZE_BLOCKS, (unsigned long)(a->bytes / a->bsize)) < 0
            || ioctl(fd, NBD_SET_FLAGS, (unsigned long)(NBD_FLAG_HAS_FLAGS | NBD_FLAG_SEND_FLUSH |
                                                        (a->readonly ? NBD_FLAG_READ_ONLY : 0))) < 0) {
            err = -errno;
            ioctl(fd, NBD_CLEAR_SOCK);
            close(fd);
            return err;
        }
        slots[i].fd = fd;
        return i;
    }
    return err;
}

static void detach(int i)
{
    if (i < 0 || i >= MAX_NBD || slots[i].fd < 0)
        return;
    ioctl(slots[i].fd, NBD_CLEAR_SOCK); /* (NBD_DO_IT returns) */
    pthread_join(slots[i].t, 0);
    close(slots[i].fd);
    slots[i].fd = -1;
}

/* a TAP named name with address mac: its descriptor (name: what it got), or -errno */
static int make_tap(char *name, const uint8_t *mac)
{
    int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    memcpy(r.ifr_name, name, 15);
    r.ifr_flags = IFF_TAP_ | IFF_NO_PI_;
    if (ioctl(fd, TUNSETIFF_, &r) < 0) {
        int e = -errno;
        close(fd);
        return e;
    }
    memcpy(name, r.ifr_name, 16);
    name[15] = 0;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    memset(&r.ifr_hwaddr, 0, sizeof r.ifr_hwaddr);
    r.ifr_hwaddr.sa_family = 1;         /* ARPHRD_ETHER */
    memcpy(r.ifr_hwaddr.sa_data, mac, 6);
    if (s < 0 || ioctl(s, SIOCSIFHWADDR_, &r) < 0) {
        int e = -errno;
        if (s >= 0)
            close(s);
        close(fd);
        return e;
    }
    close(s);
    return fd;
}

/* the TAP asked for, its descriptor sent back */
static int send_tap(int s, const struct ask *a)
{
    struct tap_back b;
    memset(&b, 0, sizeof b);
    memcpy(b.name, a->name, 16);
    b.name[15] = 0;
    int fd = make_tap(b.name, a->mac);
    b.got = fd < 0 ? fd : 0;
    struct iovec io = { &b, sizeof b };
    char cbuf[CMSG_SPACE(sizeof(int))];
    memset(cbuf, 0, sizeof cbuf);
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    if (fd >= 0) {
        m.msg_control = cbuf;
        m.msg_controllen = sizeof cbuf;
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    int r = sendmsg(s, &m, 0) == (ssize_t)sizeof b ? 0 : -1;
    if (fd >= 0)
        close(fd);                      /* (the driver's now: the TAP lives as long as its copy) */
    return r;
}

static void keeper(int s)
{
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < MAX_NBD; i++)
        slots[i].fd = -1;
    for (;;) {
        struct ask a;
        struct iovec io = { &a, sizeof a };
        char cbuf[CMSG_SPACE(sizeof(int))];
        struct msghdr m;
        memset(&m, 0, sizeof m);
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        m.msg_control = cbuf;
        m.msg_controllen = sizeof cbuf;
        ssize_t r = recvmsg(s, &m, MSG_CMSG_CLOEXEC);
        if (r <= 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;                      /* the driver is gone */
        int fd = -1;
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            memcpy(&fd, CMSG_DATA(c), sizeof fd);
        if (r != sizeof a)
            a.op = 0;
        if (a.op == ASK_ATTACH) {
            int32_t got = fd < 0 ? -EBADF : attach(fd, &a);
            if (fd >= 0)
                close(fd);              /* (the nbd holds it now, or it failed) */
            if (write(s, &got, sizeof got) != sizeof got)
                break;
            if (got >= 0)               /* (after the answer: its first reads wait for the driver) */
                pthread_create(&slots[got].t, 0, serve, &slots[got]);
        } else {
            if (fd >= 0)
                close(fd);
            if (a.op == ASK_DETACH)
                detach(a.index);
            else if (a.op == ASK_TAP && send_tap(s, &a) < 0)
                break;
        }
    }
    for (int i = 0; i < MAX_NBD; i++)
        detach(i);
    _exit(0);
}

/* ---- the driver's side ---- */

int nbdkeeper_start(void)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, sv) < 0)
        return -1;
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    if (pid == 0) {
        for (int fd = 3; fd < 1024; fd++)       /* (nothing of the driver's but our socket) */
            if (fd != sv[1])
                close(fd);
        keeper(sv[1]);
    }
    close(sv[1]);
    ctl = sv[0];
    return 0;
}

int nbdkeeper_attach(int fd, uint64_t bytes, uint32_t bsize, int readonly)
{
    if (ctl < 0)
        return -ENOSYS;
    struct ask a;
    memset(&a, 0, sizeof a);
    a.op = ASK_ATTACH;
    a.bytes = bytes;
    a.bsize = bsize;
    a.readonly = readonly;
    struct iovec io = { &a, sizeof a };
    char cbuf[CMSG_SPACE(sizeof(int))];
    memset(cbuf, 0, sizeof cbuf);
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    if (sendmsg(ctl, &m, 0) != sizeof a)
        return -errno;
    int32_t got;
    ssize_t r;
    while ((r = read(ctl, &got, sizeof got)) < 0 && errno == EINTR)
        ;
    return r == sizeof got ? got : -EPIPE;
}

void nbdkeeper_detach(int index)
{
    struct ask a;
    memset(&a, 0, sizeof a);
    a.op = ASK_DETACH;
    a.index = index;
    if (ctl >= 0 && write(ctl, &a, sizeof a) < 0)
        fprintf(stderr, "nbdkeeper: detach nbd%d: %s\n", index, strerror(errno));
}

int nbdkeeper_tap(const char *name, const uint8_t *mac, char *got)
{
    struct ask a;
    memset(&a, 0, sizeof a);
    a.op = ASK_TAP;
    snprintf(a.name, sizeof a.name, "%s", name);
    memcpy(a.mac, mac, 6);
    if (ctl < 0) {                      /* (no keeper: root ourselves, or not) */
        memcpy(got, a.name, 16);
        return make_tap(got, mac);
    }
    if (write(ctl, &a, sizeof a) != (ssize_t)sizeof a)
        return -errno;
    struct tap_back b;
    struct iovec io = { &b, sizeof b };
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr m;
    ssize_t r;
    do {
        memset(&m, 0, sizeof m);
        m.msg_iov = &io;
        m.msg_iovlen = 1;
        m.msg_control = cbuf;
        m.msg_controllen = sizeof cbuf;
        r = recvmsg(ctl, &m, MSG_CMSG_CLOEXEC);
    } while (r < 0 && errno == EINTR);
    if (r != (ssize_t)sizeof b)
        return -EPIPE;
    int fd = -1;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    if (c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
        memcpy(&fd, CMSG_DATA(c), sizeof fd);
    if (b.got < 0) {
        if (fd >= 0)
            close(fd);
        return b.got;
    }
    if (fd < 0)
        return -EPROTO;
    memcpy(got, b.name, 16);
    return fd;
}

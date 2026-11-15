/* nbdkeeper: see nbdkeeper.h. Driver and keeper talk over a datagram
   socketpair: struct ask (with the disk's socket as SCM_RIGHTS for an
   attach), and for an attach an int back. */
#define _GNU_SOURCE
#include "nbdkeeper.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/nbd.h>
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

enum { ASK_ATTACH = 1, ASK_DETACH = 2 };

struct ask {
    int32_t op, index;
    uint64_t bytes;
    uint32_t bsize;
    int32_t readonly;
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
    struct ask a = { ASK_ATTACH, 0, bytes, bsize, readonly };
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
    struct ask a = { ASK_DETACH, index, 0, 0, 0 };
    if (ctl >= 0 && write(ctl, &a, sizeof a) < 0)
        fprintf(stderr, "nbdkeeper: detach nbd%d: %s\n", index, strerror(errno));
}

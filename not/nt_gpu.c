/* NOT: \Device\NotGpu (ticket 0120): a Windows program's stream to the host's GPU, through not-gpu (NOT's 3D
   helper, not/not-gpu.c: virglrenderer on the host's EGL). The protocol and the IOCTL: not/notgpu.h.

   The stream's ends: a socketpair made in the program (delegated), so its end is an ordinary file handle
   (H_FILE: NtReadFile/NtWriteFile delegated, the bytes straight between its memory and the socket). NOT takes
   the other end (pidfd_getfd: NOT reaches into the program, never the other way), starts not-gpu on it as fd 3
   (twice forked: init reaps it), and closes the program's copy. A program gets its own not-gpu: its GL state
   and its mistakes stay its own; virglrenderer checks each command.

   A resource's memory comes as SCM_RIGHTS on the stream: IOCTL_NOTGPU_RECV_FD has the program take it
   (recvmsg, delegated) and makes it a section (H_SECTION on that fd, MAP_SHARED when mapped). The byte sent with
   the fd (tools/virgl-vtest.patch, 0169) is where the memory's data starts in it, in pages: 0 for a plain one;
   lavapipe's exported memory has a header first. The section is the data only: its views start there. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <stddef.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include "not.h"
#include "notgpu.h"

#define L_socketpair 53
#define L_recvmsg 47
#define STATUS_BUFFER_TOO_SMALL_ 0xC0000023u
#define STATUS_PIPE_BROKEN 0xC000014Bu
#define STATUS_INVALID_DEVICE_STATE 0xC0000184u
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST 0xC0000010u
#endif

static uint32_t iosb(struct call *c, uint64_t addr, uint32_t status, uint64_t info)
{
    uint64_t b[2] = { status, info };   /* Status (pointer-sized), Information */
    if (addr && poke(c->q.pid, addr, b, sizeof b))
        return STATUS_ACCESS_VIOLATION;
    return status;
}

static const char *helper(char *path, size_t n)
{
    const char *dir = getenv("NOT_LIBEXEC") ? getenv("NOT_LIBEXEC") : "/usr/lib/not";
    snprintf(path, n, "%s/not-gpu", dir);
    return access(path, X_OK) ? 0 : path;
}

/* not-gpu started on fd (NOT's, closed here): 0, or -1 */
static int start(int fd, const char *path)
{
    pid_t p = fork();
    if (p == 0) {
        if (fork() == 0) {              /* (the grandchild: init its parent once the child is gone) */
            dup2(fd, 3);                /* (dup2 clears close-on-exec) */
            for (int i = 4; i < 1024; i++)
                close(i);
            execl(path, path, (char *)0);
            fprintf(stderr, "not: gpu: %s: %s\n", path, strerror(errno));
            _exit(127);
        }
        _exit(0);
    }
    close(fd);
    if (p < 0)
        return -1;
    int st;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR)
        ;
    return 0;
}

/* v[0] the pair's address in the program, v[1] its end (the handle's), v[2] the other */
static void opened(struct call *c, int64_t r)
{
    (void)r;                            /* (the program's copy of not-gpu's end: closed, or not; either way) */
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_FILE, &h);
    if (!hv) {                          /* (the program's end left open: closed with the process) */
        done(c, iosb(c, arg(c, 3), STATUS_INSUFFICIENT_RESOURCES, 0));
        return;
    }
    h->fd = (int)c->v[1];
    h->name = strdup("\\Device\\NotGpu");
    if (poke(c->q.pid, arg(c, 0), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint64_t io[2] = { STATUS_SUCCESS, 1 /* FILE_OPENED */ };
    poke(c->q.pid, arg(c, 3), io, sizeof io);
    done(c, STATUS_SUCCESS);
}

static void paired(struct call *c, int64_t r)
{
    int sv[2];
    char path[512];
    if (r < 0 || peek(c->q.pid, c->v[0], sv, sizeof sv)) {
        done(c, iosb(c, arg(c, 3), r < 0 ? from_errno(r) : STATUS_ACCESS_VIOLATION, 0));
        return;
    }
    c->v[1] = (uint64_t)sv[0], c->v[2] = (uint64_t)sv[1];
    int pf = (int)syscall(SYS_pidfd_open, c->q.pid, 0);
    int fd = pf < 0 ? -1 : (int)syscall(SYS_pidfd_getfd, pf, sv[1], 0);
    if (pf >= 0)
        close(pf);
    if (fd < 0 || !helper(path, sizeof path) || start(fd, path) < 0) {
        fprintf(stderr, "not: %d: gpu: not-gpu not started (%s)\n", c->q.pid, fd < 0 ? strerror(errno) : "no helper");
        if (fd >= 0)
            close(fd);
        done(c, iosb(c, arg(c, 3), STATUS_OBJECT_NAME_NOT_FOUND, 0));  /* (the program's two ends: left, closed with it) */
        return;
    }
    delegate(c, opened, L_close, (uint64_t)sv[1], 0, 0, 0, 0, 0);
}

int gpu_open(struct call *c, const char *nt)
{
    if (strcasecmp(nt, "\\??\\NotGpu") && strcasecmp(nt, "\\Device\\NotGpu"))
        return 0;
    char path[512];
    if (!helper(path, sizeof path)) {   /* (no not-gpu here: the program keeps its software GL) */
        done(c, iosb(c, arg(c, 3), STATUS_OBJECT_NAME_NOT_FOUND, 0));
        return 1;
    }
    int z[2] = { -1, -1 };
    c->v[0] = scratch(c, 0, z, sizeof z);
    delegate(c, paired, L_socketpair, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, c->v[0], 0, 0);
    return 1;
}

int gpu_handle(struct handle *h)
{
    return h && h->kind == H_FILE && h->name && !strcmp(h->name, "\\Device\\NotGpu");
}

/* ---- IOCTL_NOTGPU_RECV_FD: v[0] the message's room in the program, v[1] the fd taken, v[2] the stat's room ---- */

struct rmsg {                           /* (as the program's Linux sees them) */
    uint64_t name, namelen, iov, iovlen, control, controllen;
    int32_t flags, pad;
    uint64_t base, len;                 /* the iovec */
    uint8_t ctl[24];                    /* CMSG_SPACE(sizeof(int)) */
    uint8_t byte, pad2[7];
};

static void recv_reply(struct call *c, uint32_t st, uint64_t section, uint64_t size)
{
    struct notgpu_fd o = { section, size };
    uint64_t room = (uint32_t)arg(c, 9), n = 0;
    if (!st && room < sizeof o)
        st = STATUS_BUFFER_TOO_SMALL_;
    if (!st && poke(c->q.pid, arg(c, 8), &o, sizeof o))
        st = STATUS_ACCESS_VIOLATION;
    if (!st)
        n = sizeof o;
    else if (section)
        handle_free(c->q.pid, section);
    uint64_t io[2] = { st, n };
    if (arg(c, 4))
        poke(c->q.pid, arg(c, 4), io, sizeof io);
    done(c, st);
}

static void dropped(struct call *c, int64_t r)
{
    (void)r;
    recv_reply(c, STATUS_INVALID_DEVICE_STATE, 0, 0);
}

static void statted(struct call *c, int64_t r)
{
    struct stat sb;
    if (r < 0 || peek(c->q.pid, c->v[2], &sb, sizeof sb) || !S_ISREG(sb.st_mode) || sb.st_size <= 0) {
        delegate(c, dropped, L_close, c->v[1], 0, 0, 0, 0, 0);    /* (not memory: closed, the call failed) */
        return;
    }
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_SECTION, &h);
    if (!hv) {
        recv_reply(c, STATUS_INSUFFICIENT_RESOURCES, 0, 0);
        return;
    }
    h->fd = (int)c->v[1];
    h->x[0] = 0;                        /* (data, not an image) */
    uint64_t start = c->v[3] * 4096;    /* (the data's start: the byte sent with the fd) */
    if (start >= (uint64_t)sb.st_size)
        start = 0;
    h->x[1] = (uint64_t)sb.st_size - start;
    h->x[2] = 0x04;                     /* PAGE_READWRITE */
    h->x[3] = c->v[1];                  /* (views map this fd, shared) */
    h->x[4] = start;
    recv_reply(c, STATUS_SUCCESS, hv, h->x[1]);
}

static void received(struct call *c, int64_t r)
{
    struct rmsg m;
    if (r <= 0 || peek(c->q.pid, c->v[0], &m, sizeof m)) {
        recv_reply(c, r == 0 ? STATUS_PIPE_BROKEN : r < 0 ? from_errno(r) : STATUS_ACCESS_VIOLATION, 0, 0);
        return;
    }
    struct cmsghdr ch;
    memcpy(&ch, m.ctl, sizeof ch);
    if (m.controllen < CMSG_LEN(sizeof(int)) || ch.cmsg_level != SOL_SOCKET || ch.cmsg_type != SCM_RIGHTS) {
        recv_reply(c, STATUS_INVALID_DEVICE_STATE, 0, 0);   /* (bytes where a descriptor was due: the stream's off) */
        return;
    }
    int fd;
    memcpy(&fd, m.ctl + CMSG_LEN(0), sizeof fd);
    c->v[1] = (uint64_t)fd;
    c->v[3] = m.byte;                   /* (the data's start in pages; 0 but for lavapipe's memory) */
    struct stat z;
    memset(&z, 0, sizeof z);
    c->v[2] = scratch(c, 1, &z, sizeof z);
    delegate(c, statted, L_fstat, c->v[1], c->v[2], 0, 0, 0, 0);
}

void gpu_ioctl(struct call *c, struct handle *h)
{
    if ((uint32_t)arg(c, 5) != IOCTL_NOTGPU_RECV_FD) {
        done(c, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    struct rmsg m;
    memset(&m, 0, sizeof m);
    uint64_t at = scratch(c, 0, &m, sizeof m);              /* (its place first: the pointers inside point there) */
    m.iov = at + offsetof(struct rmsg, base), m.iovlen = 1;
    m.control = at + offsetof(struct rmsg, ctl), m.controllen = sizeof m.ctl;
    m.base = at + offsetof(struct rmsg, byte), m.len = 1;
    if (poke(c->q.pid, at, &m, sizeof m)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    c->v[0] = at;
    delegate(c, received, L_recvmsg, (uint64_t)h->fd, at, MSG_CMSG_CLOEXEC, 0, 0, 0);
}

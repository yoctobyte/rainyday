/* NNT, "Not NT": the userland server of NT processes (ticket 0084). The
   kernel (RULSW, ticket 0083) forwards each NT system call of an NT
   process here over /dev/rulsw; NNT answers with the NT status, or has
   the calling thread run a Linux call in its own context (delegation:
   NtWriteFile becomes write() on the client's own buffer, so the data
   never passes through here). The messages: include/uapi/rainyday/rulsw.h.

   M0 (0083's plan): handles 4, 8, 12 are the client's fds 0, 1, 2;
   NtWriteFile, NtReadFile, NtClose, NtTerminateProcess. Every other call
   answers STATUS_NOT_IMPLEMENTED, logged by name.

     nnt [-v]          (root: /dev/rulsw is CAP_SYS_ADMIN's) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>
#include <rainyday/rulsw.h>
#include "ntnames.h"

#define STATUS_SUCCESS            0x00000000u
#define STATUS_UNSUCCESSFUL       0xC0000001u
#define STATUS_NOT_IMPLEMENTED    0xC0000002u
#define STATUS_INVALID_HANDLE     0xC0000008u
#define STATUS_ACCESS_VIOLATION   0xC0000005u
#define STATUS_END_OF_FILE        0xC0000011u
#define STATUS_IO_DEVICE_ERROR    0xC0000185u

static int dev, verbose;

/* a call waiting for its delegated Linux call's result */
#define NPEND 256
static struct pend {
    uint64_t tag;
    int pid, op;
    uint64_t iosb;                      /* the client's IO_STATUS_BLOCK */
} pend[NPEND];
enum { OP_NONE, OP_READ, OP_WRITE };

static struct pend *pend_new(uint64_t tag)
{
    for (int i = 0; i < NPEND; i++)
        if (pend[i].op == OP_NONE) {
            pend[i].tag = tag;
            return &pend[i];
        }
    return 0;
}

static struct pend *pend_find(uint64_t tag)
{
    for (int i = 0; i < NPEND; i++)
        if (pend[i].op != OP_NONE && pend[i].tag == tag)
            return &pend[i];
    return 0;
}

static const char *call_name(uint64_t nr)
{
    return nr < NT_NCALLS ? nt_calls[nr].name : "(beyond the table)";
}

static int peek(int pid, uint64_t addr, void *buf, size_t n)
{
    struct iovec l = { buf, n }, r = { (void *)addr, n };
    return process_vm_readv(pid, &l, 1, &r, 1, 0) == (ssize_t)n ? 0 : -1;
}

static int poke(int pid, uint64_t addr, const void *buf, size_t n)
{
    struct iovec l = { (void *)buf, n }, r = { (void *)addr, n };
    return process_vm_writev(pid, &l, 1, &r, 1, 0) == (ssize_t)n ? 0 : -1;
}

/* the i-th argument (0-based) of the call: four in registers, the rest on
   the stack above the ntdll stub's return address and home space */
static int arg(const struct rulsw_req *q, int i, uint64_t *v)
{
    if (i < 4) {
        *v = q->arg[i];
        return 0;
    }
    return peek(q->pid, q->rsp + 0x28 + 8 * (uint64_t)(i - 4), v, 8);
}

static void reply_done(uint64_t tag, uint32_t status)
{
    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_DONE, .tag = tag, .status = status };
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
        fprintf(stderr, "nnt: reply to %llx: %s\n", (unsigned long long)tag, strerror(errno));
}

static void reply_linux(uint64_t tag, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2)
{
    struct rulsw_rep r = { .magic = RULSW_MAGIC, .kind = RULSW_LINUX, .tag = tag, .nr = nr,
                           .a = { a0, a1, a2 } };
    if (write(dev, &r, sizeof r) != sizeof r && verbose)
        fprintf(stderr, "nnt: delegate to %llx: %s\n", (unsigned long long)tag, strerror(errno));
}

/* M0's handles: 4, 8, 12 are fds 0, 1, 2 */
static int handle_fd(uint64_t h)
{
    return h == 4 || h == 8 || h == 12 ? (int)(h / 4 - 1) : -1;
}

static void call(const struct rulsw_req *q)
{
    if (verbose)
        fprintf(stderr, "nnt: %d/%d %s\n", q->pid, q->tid, call_name(q->nr));
    switch (q->nr) {
    case NR_NtWriteFile:
    case NR_NtReadFile: {               /* handle, event, apc, apcctx, iosb, buffer, length, offset, key */
        uint64_t iosb, buf, len;
        int fd = handle_fd(q->arg[0]);
        if (fd < 0) {
            reply_done(q->tag, STATUS_INVALID_HANDLE);
            return;
        }
        if (arg(q, 4, &iosb) || arg(q, 5, &buf) || arg(q, 6, &len)) {
            reply_done(q->tag, STATUS_ACCESS_VIOLATION);
            return;
        }
        struct pend *p = pend_new(q->tag);
        if (!p) {
            reply_done(q->tag, STATUS_UNSUCCESSFUL);
            return;
        }
        p->pid = q->pid;
        p->op = q->nr == NR_NtWriteFile ? OP_WRITE : OP_READ;
        p->iosb = iosb;
        reply_linux(q->tag, p->op == OP_WRITE ? 1 : 0, (uint64_t)fd, buf, (uint32_t)len);
        return;
    }
    case NR_NtClose:
        reply_done(q->tag, handle_fd(q->arg[0]) >= 0 ? STATUS_SUCCESS : STATUS_INVALID_HANDLE);
        return;
    case NR_NtTerminateProcess:         /* handle (-1: this one), status */
        if (q->arg[0] != (uint64_t)-1) {
            reply_done(q->tag, STATUS_NOT_IMPLEMENTED);
            return;
        }
        reply_linux(q->tag, 231, (uint32_t)q->arg[1], 0, 0);   /* exit_group: no result comes back */
        return;
    }
    fprintf(stderr, "nnt: not implemented: %s (%llu)\n", call_name(q->nr), (unsigned long long)q->nr);
    reply_done(q->tag, STATUS_NOT_IMPLEMENTED);
}

static void result(const struct rulsw_req *q)
{
    struct pend *p = pend_find(q->tag);
    if (!p) {
        reply_done(q->tag, STATUS_UNSUCCESSFUL);
        return;
    }
    uint32_t status = STATUS_SUCCESS;
    uint64_t info = 0;
    if (q->result < 0)
        status = STATUS_IO_DEVICE_ERROR;
    else if (q->result == 0 && p->op == OP_READ)
        status = STATUS_END_OF_FILE;
    else
        info = (uint64_t)q->result;
    uint64_t iosb[2] = { status, info };        /* Status (with its pointer-sized padding), Information */
    if (p->iosb && poke(p->pid, p->iosb, iosb, sizeof iosb))
        status = STATUS_ACCESS_VIOLATION;
    p->op = OP_NONE;
    reply_done(q->tag, status);
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    dev = open("/dev/rulsw", O_RDWR);
    if (dev < 0) {
        perror("nnt: /dev/rulsw");
        return 1;
    }
    fprintf(stderr, "nnt: ready (%d NT calls known)\n", NT_NCALLS);
    for (;;) {
        struct rulsw_req q;
        ssize_t n = read(dev, &q, sizeof q);
        if (n < 0 && errno == EINTR)
            continue;
        if (n != sizeof q || q.magic != RULSW_MAGIC) {
            perror("nnt: read");
            return 1;
        }
        if (q.kind == RULSW_CALL)
            call(&q);
        else if (q.kind == RULSW_RESULT)
            result(&q);
        else if (q.kind == RULSW_GONE) {
            struct pend *p = pend_find(q.tag);
            if (p)
                p->op = OP_NONE;
        }
    }
}

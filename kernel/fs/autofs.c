/* Rainyday: autofs, protocol 5, direct mounts (systemd's .automount
   units: x-systemd.automount in fstab, binfmt_misc). Mounted with
   "fd=N,pgrp=P,minproto=5,maxproto=5,direct": an empty directory that,
   when a walk goes into it (a name looked up in it, or it opened), sends
   a missing_direct packet down the pipe and holds the walker until the
   daemon answers (/dev/autofs's READY or FAIL with the packet's token);
   by then the daemon has mounted the real filesystem on top, which the
   walk goes on into. The daemon's own process group passes through (it
   mounts there), as do stat and the like (only a look inside triggers).
   A pipe nobody reads, CATATONIC or the unmount: every walker let go with
   ENOENT and no more packets. /dev/autofs (misc 10:235) takes the
   dev-ioctls systemd and automount use (auto_dev-ioctl.h, version 1.1).
   Not here: indirect and offset mounts, expiry (EXPIRE says EAGAIN:
   nothing to expire; the daemon unmounts when it likes). */
#include "../fs.h"
#include "../proc.h"
#include "../errno.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../uaccess.h"
#include "../cred.h"
#include "autofs.h"
#include "asm/fcntl.h"

#define PROTO           5
#define SUBPROTO        2               /* (what Linux 6 says: protocol 5.2) */
#define PTYPE_MISSING_DIRECT 5
#define PKT_SIZE (_Alignof(struct { uint64_t v; }) == 4 ? 300 : 304)      /* struct autofs_v5_packet, padded (not on i386) */
#define MAGIC           0x0187

struct await {
    struct await *next;
    uint32_t token;
    int done, status;
    int waiters;                        /* walkers asleep on it */
};

struct autofs_sb {
    struct file *pipe;                  /* its write end (held) */
    int pgrp;
    int catatonic;
    uint64_t timeout;
    uint32_t dev;
    struct inode *root;
    struct await *waits;
    uint32_t next_token;
};

uint32_t fs_new_dev(void);              /* (fs/ramfs.c) */
long sys_close(long fd);

/* an option's number ("name=123"), or -1; a bare word's presence */
static long opt_num(const char *opts, const char *name, int base)
{
    size_t nl = strlen(name);
    for (const char *o = opts; o && *o;) {
        if (strncmp(o, name, nl) == 0 && o[nl] == '=') {
            const char *d = o + nl + 1;
            long v = 0;
            if (*d < '0' || *d > '9')
                return -1;
            while (*d >= '0' && *d < '0' + base && *d <= '9')
                v = v * base + (*d++ - '0');
            return *d && *d != ',' ? -1 : v;
        }
        while (*o && *o != ',')
            o++;
        if (*o == ',')
            o++;
    }
    return -1;
}

static int opt_word(const char *opts, const char *w)
{
    size_t wl = strlen(w);
    for (const char *o = opts; o && *o;) {
        if (strncmp(o, w, wl) == 0 && (o[wl] == ',' || !o[wl]))
            return 1;
        while (*o && *o != ',')
            o++;
        if (*o == ',')
            o++;
    }
    return 0;
}

int autofs_mount(const char *opts, struct inode **root)
{
    long fd = opt_num(opts, "fd", 10), pgrp = opt_num(opts, "pgrp", 10);
    long minp = opt_num(opts, "minproto", 10), maxp = opt_num(opts, "maxproto", 10);
    if (fd < 0)
        return -EINVAL;
    if ((minp >= 0 && minp > PROTO) || (maxp >= 0 && maxp < PROTO))
        return -EINVAL;                 /* (only 5 is spoken) */
    if (opt_word(opts, "indirect") || opt_word(opts, "offset"))
        return -EINVAL;
    struct file *f = fd_get(fd);
    if (!f || f->kind != FILE_PIPE || !f->pipe_write)
        return -EBADF;
    struct autofs_sb *sb = kzalloc(sizeof *sb);
    struct inode *ip = sb ? fs_instance() : 0;
    if (!ip) {
        kfree(sb);
        return -ENOMEM;
    }
    f->refs++;
    sb->pipe = f;
    sb->pgrp = pgrp >= 0 ? (int)pgrp : current->pgid;
    sb->dev = fs_new_dev();
    sb->root = ip;
    sb->next_token = 1;
    ip->mode = S_IFDIR | 0755;
    ip->dev = sb->dev;
    ip->autofs = sb;
    *root = ip;
    return 0;
}

/* every walker let go (status), no more packets */
static void go_catatonic(struct autofs_sb *sb, int status)
{
    sb->catatonic = 1;
    for (struct await *w = sb->waits; w; w = w->next)
        if (!w->done) {
            w->done = 1;
            w->status = status;
        }
    wakeup(sb);
    if (sb->pipe) {
        file_close(sb->pipe);
        sb->pipe = 0;
    }
}

void autofs_umount(struct inode *root)
{
    struct autofs_sb *sb = root->autofs;
    if (sb)
        go_catatonic(sb, -ENOENT);      /* (the sb stays: walkers may still hold it) */
}

int autofs_trigger(struct inode *ip)
{
    struct autofs_sb *sb = ip->autofs;
    if (!sb || sb->catatonic || current->pgid == sb->pgrp)
        return 0;
    struct await *w = 0;
    for (struct await *x = sb->waits; x; x = x->next)
        if (!x->done)
            w = x;                      /* (one request at a time: the others wait on it) */
    if (!w) {
        if (!(w = kzalloc(sizeof *w)))
            return -ENOMEM;
        w->token = sb->next_token++;
        w->next = sb->waits;
        sb->waits = w;
        uint8_t pkt[PKT_SIZE];
        memset(pkt, 0, sizeof pkt);
        int32_t v = PROTO, type = PTYPE_MISSING_DIRECT;
        uint32_t u32;
        uint64_t ino = ip->ino;
        memcpy(pkt + 0, &v, 4);
        memcpy(pkt + 4, &type, 4);
        memcpy(pkt + 8, &w->token, 4);
        memcpy(pkt + 12, &sb->dev, 4);
        memcpy(pkt + 16, &ino, 8);
        u32 = current->uid;
        memcpy(pkt + 24, &u32, 4);
        u32 = current->gid;
        memcpy(pkt + 28, &u32, 4);
        u32 = (uint32_t)current->pid;
        memcpy(pkt + 32, &u32, 4);
        u32 = (uint32_t)current->tgid;
        memcpy(pkt + 36, &u32, 4);
        /* len 0, name "": a direct mount's own (pkt + 40) */
        if (pipe_write(sb->pipe->pipe, (const char *)pkt, sizeof pkt, 1) != (long)sizeof pkt)
            go_catatonic(sb, -ENOENT);  /* (nobody to read it: the daemon gone) */
    }
    w->waiters++;
    int r = 0;
    while (!w->done)
        if ((r = sleep_on(sb)) < 0)
            break;
    int st = r < 0 ? r : w->status;
    if (--w->waiters == 0 && w->done) {     /* (the last one out frees it) */
        struct await **pp = &sb->waits;
        while (*pp && *pp != w)
            pp = &(*pp)->next;
        if (*pp)
            *pp = w->next;
        kfree(w);
    }
    return st;
}

static int answer(struct autofs_sb *sb, uint32_t token, int status)
{
    for (struct await *w = sb->waits; w; w = w->next)
        if (w->token == token && !w->done) {
            w->done = 1;
            w->status = status;
            wakeup(sb);
            return 0;
        }
    return -ENXIO;                      /* (no such request) */
}

/* ---- /dev/autofs ---- */
#define DEV_IOC_BASE 0x71
enum { C_VERSION, C_PROTOVER, C_PROTOSUBVER, C_OPENMOUNT, C_CLOSEMOUNT, C_READY, C_FAIL, C_SETPIPEFD,
       C_CATATONIC, C_TIMEOUT, C_REQUESTER, C_EXPIRE, C_ASKUMOUNT, C_ISMOUNTPOINT };
#define HDR 24                          /* struct autofs_dev_ioctl without the path */

int autofs_dev_open(struct file **out, int flags)
{
    struct file *f = file_new(FILE_AUTOFS, flags);
    if (!f)
        return -ENOMEM;
    *out = f;
    return 0;
}

static struct autofs_sb *sb_of_fd(int32_t fd)
{
    struct file *f = fd_get_raw(fd);    /* (OPENMOUNT's is an O_PATH one) */
    return f && f->inode ? f->inode->autofs : 0;
}

long autofs_dev_ioctl(struct file *f, uint64_t req, unsigned long arg)
{
    (void)f;
    if (((req >> 8) & 0xFF) != 0x93)
        return -ENOTTY;
    int cmd = (int)(req & 0xFF) - DEV_IOC_BASE;
    if (cmd < 0 || cmd > C_ISMOUNTPOINT)
        return -ENOTTY;
    if (cmd != C_VERSION && !capable(CAP_SYS_ADMIN))
        return -EPERM;
    uint8_t p[HDR + 256];
    if (copy_from_user(p, arg, HDR) < 0)
        return -EFAULT;
    uint32_t major, size;
    int32_t ioctlfd;
    memcpy(&major, p, 4);
    memcpy(&size, p + 8, 4);
    memcpy(&ioctlfd, p + 12, 4);
    if (major != 1 || size < HDR || size > HDR + 255)
        return -EINVAL;
    size_t plen = size - HDR;
    if (plen && copy_from_user(p + HDR, arg + HDR, plen) < 0)
        return -EFAULT;
    p[HDR + plen] = 0;
    uint32_t a0, a1;
    memcpy(&a0, p + 16, 4);
    memcpy(&a1, p + 20, 4);
    struct autofs_sb *sb = 0;
    if (cmd != C_VERSION && cmd != C_OPENMOUNT && cmd != C_ISMOUNTPOINT && cmd != C_REQUESTER &&
        !(sb = sb_of_fd(ioctlfd)))
        return -EBADF;
    long r = 0;
    switch (cmd) {
    case C_VERSION:
        a0 = a1 = 0;
        major = 1;
        memcpy(p, &major, 4);
        memcpy(p + 4, &major, 4);       /* (minor 1 too) */
        break;
    case C_PROTOVER:
        a0 = PROTO;
        break;
    case C_PROTOSUBVER:
        a0 = SUBPROTO;
        break;
    case C_OPENMOUNT: {                 /* path: the mount point; an fd on its autofs root, without a trigger */
        if (!plen)
            return -EINVAL;
        struct path at;
        if ((r = fs_lookup_path(current->cwd, (const char *)p + HDR, &at)) < 0)
            return r;
        struct path top = at;           /* (mount_down already: the topmost; the autofs one is under any other) */
        while (top.ip && !top.ip->autofs && mount_up(&top))
            ;
        if (!top.ip || !top.ip->autofs || (a0 && top.ip->dev != a0))
            return -ENOENT;
        struct file *nf = file_open_path(top.ip, O_DIRECTORY);
        if (!nf)
            return -ENOMEM;
        mount_hold(nf->mnt = top.mnt);
        int fd = fd_install(nf, 0, 1);
        if (fd < 0) {
            file_close(nf);
            return fd;
        }
        ioctlfd = fd;
        memcpy(p + 12, &ioctlfd, 4);
        break;
    }
    case C_CLOSEMOUNT:
        return sys_close(ioctlfd);
    case C_READY:
        return answer(sb, a0, 0);
    case C_FAIL:
        return answer(sb, a0, (int32_t)a1 < 0 ? (int32_t)a1 : -ENOENT);
    case C_SETPIPEFD: {
        struct file *pf = fd_get((int32_t)a0);
        if (!pf || pf->kind != FILE_PIPE || !pf->pipe_write)
            return -EBADF;
        if (sb->pipe)
            file_close(sb->pipe);
        pf->refs++;
        sb->pipe = pf;
        sb->catatonic = 0;
        sb->pgrp = current->pgid;
        break;
    }
    case C_CATATONIC:
        go_catatonic(sb, -ENOENT);
        break;
    case C_TIMEOUT: {
        uint64_t t, old = sb->timeout;
        memcpy(&t, p + 16, 8);
        sb->timeout = t;
        memcpy(p + 16, &old, 8);
        a0 = (uint32_t)old;
        a1 = (uint32_t)(old >> 32);
        break;
    }
    case C_REQUESTER:                   /* who asked last: the uid and gid (ours: not kept) */
        a0 = a1 = 0;
        break;
    case C_EXPIRE:
        return -EAGAIN;                 /* (nothing to expire) */
    case C_ASKUMOUNT: {
        struct path pr = { mount_find(sb->root), sb->root };
        a0 = mount_down(pr).ip == sb->root;   /* (nothing mounted over it: may go) */
        break;
    }
    case C_ISMOUNTPOINT: {              /* path (or ioctlfd): is it a mount point, and an autofs one */
        struct path at;
        if (plen) {
            if ((r = fs_lookup_path(current->cwd, (const char *)p + HDR, &at)) < 0)
                return r;
        } else {
            struct file *xf = fd_get_raw(ioctlfd);
            if (!xf || !xf->inode)
                return -EBADF;
            at = (struct path){ xf->mnt, xf->inode };
        }
        int root = 0;
        mount_id_of(at, &root);
        struct path top = at;
        int is_autofs = 0;
        while (top.ip && !(is_autofs = top.ip->autofs != 0) && mount_up(&top))
            ;
        a0 = at.ip->dev;
        a1 = is_autofs ? MAGIC : 0;
        r = root;
        break;
    }
    }
    if (cmd != C_TIMEOUT) {
        memcpy(p + 16, &a0, 4);
        memcpy(p + 20, &a1, 4);
    }
    if (copy_to_user(arg, p, HDR) < 0)
        return -EFAULT;
    return r;
}

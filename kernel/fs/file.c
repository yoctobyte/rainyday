/* Rainyday: open files. Shared by descriptors (dup, fork). */
#include "../psi.h"
#include "../fs.h"
#include "../bpfdev.h"
#include "../fuse.h"
#include "autofs.h"
#include "../proc.h"
#include "../landlock.h"
#include "../tty.h"
#include "../errno.h"
#include "../cred.h"
#include "../kprintf.h"
#include "../kmalloc.h"
#include "../net/socket.h"
#include "../dev/blk.h"
#include "../dev/fb.h"
#include "../dev/input.h"
#include "../dev/vfio.h"
#include "../dev/vfio_platform.h"
#include "../dev/dri.h"
#include "../dev/usbfs.h"
#include "../rulsw.h"
#include "../ntsync.h"
#include "../kvm.h"
#include "../net/net.h"

#define O_NOCTTY 0400

static struct file console_file = { .kind = FILE_CONSOLE, .refs = 1, .flags = 2, .tty = &console_tty };

uint64_t uts_changes, mount_changes, vt_changes, swap_changes;

void changed(uint64_t *count)
{
    (*count)++;
    wakeup(&poll_chan);
}

struct file *file_new(int kind, int flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (f) {
        f->kind = kind;
        f->refs = 1;
        f->flags = flags;
    }
    return f;
}

/* a terminal's slave side; a session leader without one makes it its own */
static struct file *open_tty(struct tty *t, int flags, int *err, struct inode *ip, int noctty)
{
    struct proc *p = current;
    if (p && p->sid == p->pid && !p->ctty && !noctty && !(flags & O_NOCTTY) && !t->sid) {
        p->ctty = t;
        t->sid = p->sid;
        t->fg_pgrp = p->pgid;
    }
    if (t == &console_tty && !ip)
        return file_console();
    /* an open file of its own: its flags, and the name it was opened by
       (/dev/ttyS0 or /dev/console), for ttyname */
    struct file *f = file_new(FILE_CONSOLE, flags);
    if (!f) {
        *err = -ENOMEM;
        return 0;
    }
    f->tty = t;
    f->inode = ip;
    t->slave_ever = 1;
    tty_slave_ref(t, 1);
    return f;
}

static struct file *open_dev(struct inode *ip, int flags, int *err);

/* A file opened by a name that is not a regular file or directory: a
   device, a FIFO. It holds the inode while it is open, so a name unlinked
   meanwhile does not free it under the file (ticket 0023). */
struct file *file_hold_inode(struct file *f, struct inode *ip)
{
    if (f && f != &console_file && f->inode == ip && !f->held) {
        inode_hold(ip);
        f->held = ip;
    }
    return f;
}

struct file *file_open_dev(struct inode *ip, int flags, int *err)
{
    return file_hold_inode(open_dev(ip, flags, err), ip);
}

static struct file *open_dev(struct inode *ip, int flags, int *err)
{
    *err = 0;
    uint32_t rdev = ip->rdev;
    if (rdev == DEV_CONSOLE)            /* (never a controlling terminal by opening, as Linux) */
        return open_tty(&console_tty, flags, err, ip, 1);
    if ((rdev >> 8) == 4) {             /* a console: tty0..N, ttyS0..3 */
        unsigned minor = rdev & 0xFF;
        int n = minor == 0 ? tty_ep_console(EP_SCREEN)
              : minor >= 64 && minor < 64 + NSERIAL ? tty_ep_console(1 + (int)(minor - 64))
              : (int)minor;
        struct tty *t = tty_cons(n, 1);
        if (!t) {
            *err = n >= 1 && n <= NCONS ? -ENOMEM : -ENXIO;
            return 0;
        }
        return open_tty(t, flags, err, ip, minor == 0);
    }
    if (rdev == DEV_TTY) {
        if (!current || !current->ctty) {
            *err = -ENXIO;
            return 0;
        }
        return open_tty(current->ctty, flags, err, ip, 1);
    }
    if (rdev == DEV_PTMX) {
        struct tty *t = pty_open_master();
        struct file *f = t ? file_new(FILE_PTM, flags) : 0;
        if (!f) {
            if (t)
                pty_close_master(t);
            *err = t ? -ENOMEM : -ENOSPC;
            return 0;
        }
        f->tty = t;
        f->inode = ip;
        return f;
    }
    if (rdev == DEV_TTYHOST) {           /* a pty a driver serves as a device's tty */
        struct tty *t = tty_host_open(err);
        struct file *f = t ? file_new(FILE_PTM, flags) : 0;
        if (!f) {
            if (t) {
                pty_close_master(t);
                *err = -ENOMEM;
            }
            return 0;
        }
        f->tty = t;
        f->inode = ip;
        return f;
    }
    if ((rdev >> 8) == 166 || (rdev >> 8) == 188) {     /* ttyACMn, ttyUSBn: a tty-host's */
        struct tty *t = tty_alias(rdev);
        if (!t) {
            *err = -ENXIO;
            return 0;
        }
        return open_tty(t, flags, err, ip, 0);
    }
    if ((rdev >> 8) == PTS_MAJOR) {
        struct tty *t = pty_slave((int)(rdev & 0xFF));
        if (!t) {
            *err = -EIO;
            return 0;
        }
        return open_tty(t, flags, err, ip, 0);
    }
    if ((ip->mode & S_IFMT) == S_IFBLK) {
        if (!blk_find(rdev)) {
            *err = -ENXIO;
            return 0;
        }
        struct blkdev *bd = blk_find(rdev);
        if (bd->disk && bd->disk->open) {
            int e = bd->disk->open(bd->disk, flags);    /* (a CD's: is a disc there, the same one? may sleep) */
            if (e < 0 || !blk_find(rdev)) {
                *err = e < 0 ? e : -ENXIO;
                return 0;
            }
        }
        struct file *f = file_new(FILE_BLOCK, flags);
        if (!f) {
            *err = -ENOMEM;
            return 0;
        }
        f->inode = ip;
        blk_find(rdev)->opens++;        /* (a partition held: BLKPG and BLKRRPART refuse to drop it) */
        loop_open(blk_find(rdev), 1);
        return f;
    }
    int kind;
    switch (rdev) {
    case DEV_NULL:    kind = FILE_NULL; break;
    case DEV_ZERO:
    case DEV_FULL:    kind = FILE_ZERO; break;
    case DEV_RANDOM:
    case DEV_URANDOM: kind = FILE_RANDOM; break;
    case DEV_RTC:     kind = FILE_RTC; break;
    case DEV_KMSG:
        /* read: the log holds kernel addresses, CAP_SYSLOG's (as syslog
           here, Linux's dmesg_restrict=1); written: by the node's mode */
        if ((flags & 3) != 1 && !capable(CAP_SYSLOG)) {
            *err = -EPERM;
            return 0;
        }
        kind = FILE_KMSG;
        break;
    case DEV_FB0:
        if (!fb_present()) {
            *err = -ENXIO;
            return 0;
        }
        kind = FILE_FB;
        break;
    case DEV_LOOP_CONTROL: kind = FILE_LOOPCTL; break;
    case DEV_VFIO: {
        struct file *f;
        if ((*err = vfio_open(rdev, &f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_PSAUX: {
        struct file *f;
        if ((*err = mousedev_open(rdev, &f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_AUTOFS: {
        struct file *f;
        if ((*err = autofs_dev_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_FUSE: {
        struct file *f;
        if ((*err = fuse_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_UINPUT: {
        struct file *f;
        if ((*err = uinput_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_TUN: {
        struct file *f;
        if ((*err = tun_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_NTSYNC: {
        struct file *f;
        if ((*err = ntsync_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_KVM: {
        struct file *f;
        if ((*err = kvm_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_RULSW: {
        struct file *f;
        if ((*err = rulsw_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_USBHOST: {
        struct file *f;
        if ((*err = usbhost_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    case DEV_DRIHOST: {
        struct file *f;
        if ((*err = drihost_open(&f, flags)) < 0)
            return 0;
        f->inode = ip;
        return f;
    }
    default:
        if ((rdev >> 8) == VFIO_GROUP_MAJOR) {
            struct file *f;
            if ((*err = (rdev & 0xFF) >= VFIO_PLAT_MINOR ? vfio_plat_open(rdev, &f, flags) : vfio_open(rdev, &f, flags)) < 0)
                return 0;
            f->inode = ip;
            return f;
        }
        if ((rdev >> 8) == USBFS_MAJOR) {
            struct file *f;
            if ((*err = usbfs_open(rdev, &f, flags)) < 0)
                return 0;
            f->inode = ip;
            return f;
        }
        if ((rdev >> 8) == DRI_MAJOR || (rdev >> 8) == VIDEO_MAJOR || (rdev >> 8) == SOUND_MAJOR) {
            struct file *f;
            if ((*err = dri_open(rdev, &f, flags)) < 0)
                return 0;
            f->inode = ip;
            return f;
        }
        if ((rdev >> 8) == INPUT_MAJOR) {
            struct file *f;
            if ((*err = ((rdev & 0xFF) < 64 ? mousedev_open : evdev_open)(rdev, &f, flags)) < 0)
                return 0;
            f->inode = ip;
            return f;
        }
        *err = -ENXIO;
        return 0;
    }
    struct file *f = file_new(kind, flags);
    if (!f) {
        *err = -ENOMEM;
        return 0;
    }
    f->inode = ip;
    if (kind == FILE_KMSG)
        klog_first(&f->off, &f->seen);  /* (from the oldest record kept, as Linux) */
    return f;
}

/* a regular file open for writing: it may not be run meanwhile */
int file_writes(struct file *f)
{
    return f->kind == FILE_INODE && (f->flags & 3) != 0 && f->inode &&     /* O_ACCMODE */
           (f->inode->mode & S_IFMT) == S_IFREG;
}

struct file *file_open_path(struct inode *ip, int flags)
{
    struct file *f = file_new(FILE_INODE, flags | O_PATH);
    if (f) {
        f->inode = ip;
        inode_hold(ip);
    }
    return f;
}

struct file *file_open_inode(struct inode *ip, int flags)
{
    if ((ip->mode & S_IFMT) == S_IFCHR || (ip->mode & S_IFMT) == S_IFBLK) {
        int err;
        return file_open_dev(ip, flags, &err);
    }
    struct file *f = file_new(FILE_INODE, flags);
    if (f) {
        f->inode = ip;
        inode_hold(ip);
        if (file_writes(f))
            ip->writers++;
        if (ip->changes)
            f->seen = *ip->changes;     /* (changes from now on are told) */
    }
    return f;
}

void file_console_node(struct inode *ip)
{
    console_file.inode = ip;            /* (its mount when first handed out: root= may move /dev before) */
}

struct file *file_console(void)
{
    /* the mount its node is on, once /dev is mounted (init's: the first
       taker after): so a bind of /dev is not named for it, nor kept busy
       by it (ticket 0125) */
    if (console_file.inode && !console_file.mnt)
        mount_hold(console_file.mnt = mount_dev());
    console_file.refs++;
    return &console_file;
}

struct file *file_dup(struct file *f)
{
    f->refs++;
    return f;
}

void file_close(struct file *f)
{
    lock_close_fd(f);                   /* POSIX locks go on any close */
    file_put(f);
}

void file_put(struct file *f)
{
    if (--f->refs > 0 || f == &console_file)
        return;
    if (f->watched)
        epoll_forget(f);                /* (first: no entry outlives the file) */
    if (f->kind == FILE_PIPE)
        pipe_close(f->pipe, f->pipe_write);
    if (f->kind == FILE_SOCKET)
        sock_close(f->sock);
    if (f->kind == FILE_CONSOLE)
        tty_slave_ref(f->tty, -1);
    if (f->kind == FILE_PTM)
        pty_close_master(f->tty);
    if (f->kind == FILE_MQUEUE)
        mqueue_close(f);
    if (f->kind == FILE_BLOCK && f->inode) {
        struct blkdev *d = blk_find(f->inode->rdev);
        if (d && d->nmine && (f->flags & 3) != 0)
            bsync_dev(d);               /* (its writes in the cache: out at close, as Linux's last close) */
        if (d && d->opens > 0)
            d->opens--;
        loop_open(d, -1);
    }
    if (f->kind == FILE_BPF)
        bpfprog_close(f->priv);
    if (f->kind == FILE_FSCTX)
        mount_ctx_close(f->priv);
    if (f->kind == FILE_INODE && f->priv)
        mount_anon_close(f->priv);      /* fsmount's, open_tree's: a tree not attached goes */
    kfree(f->gen);                      /* (a generated file's text, ticket 0151) */
    if (f->psi_trig)
        psi_trig_free(f);
    lock_close_file(f);                 /* (before the inode may go) */
    if (f->leased)
        lease_close_file(f);
    if (f->kind == FILE_INODE && f->inode) {
        if (file_writes(f))
            f->inode->writers--;
        if (!(f->flags & O_PATH))
            fsn_close(f);
        inode_drop(f->inode);
    }
    if (FILE_IS_EVENT(f->kind))
        event_close(f);
    if (f->kind == FILE_EVDEV)
        evdev_close(f);
    if (f->kind == FILE_MOUSEDEV)
        mousedev_close(f);
    if (f->kind == FILE_UINPUT)
        uinput_close(f);
    if (f->kind == FILE_FUSE)
        fuse_dev_close(f);
    if (f->kind == FILE_SECCOMP)
        seccomp_listener_close(f);
    if (f->kind == FILE_LANDLOCK)
        landlock_file_close(f);
    if (f->kind == FILE_TUN)
        tun_close(f);
    if (f->kind == FILE_DRI)
        dri_close(f);
    if (f->kind == FILE_DRIHOST)
        drihost_close(f);
    if (f->kind == FILE_USBFS)
        usbfs_close(f);
    if (f->kind == FILE_USBHOST)
        usbhost_close(f);
    if (f->kind == FILE_RULSW)
        rulsw_close(f);
    if (f->kind == FILE_NTSYNC || f->kind == FILE_NTSYNC_OBJ)
        ntsync_close(f);
    if (f->kind == FILE_KVM || f->kind == FILE_KVM_VM || f->kind == FILE_KVM_VCPU)
        kvm_close(f);
    if (f->kind == FILE_FENCE || f->kind == FILE_DMABUF)
        dribuf_close(f);
    if (f->kind == FILE_VFIO_CONT)
        vfio_cont_close(f);
    if (f->kind == FILE_VFIO_GROUP)
        vfio_group_close(f);
    if (f->kind == FILE_VFIO_DEV)
        vfio_dev_close(f);
    if (f->kind == FILE_VFIO_PLAT)
        vfio_plat_close(f);
    if (f->mm)
        mm_drop(f->mm);
    if (f->held)
        inode_drop(f->held);            /* (last: the closes above may look at it) */
    mount_drop(f->mnt);
    kfree(f);
}

void inode_hold(struct inode *ip)
{
    ip->opens++;
}

void inode_drop(struct inode *ip)
{
    if (--ip->opens > 0)
        return;
    if (ip->ops && ip->ops->released)   /* an unlinked file goes now */
        ip->ops->released(ip);
    else if (!ip->ops && ip->nlink == 0 && (ip->mode & S_IFMT) == S_IFREG)
        fs_truncate(ip, 0);
    int heap = ip->heap;                /* (a namespace's file: gone() may free what it is in) */
    if (!ip->ops && ip->nlink == 0 && ip->gone)
        ip->gone(ip);
    if (heap)
        inode_reclaim(ip);
}

/* the removed directories some process is still in, or on its way through:
   nothing tells when it leaves, so they are looked at again (fs_sweep) */
static struct inode *dead_first, *dead_last;

static void dead_add(struct inode *ip)
{
    ip->dead = 1;
    ip->dead_next = 0;
    *(dead_last ? &dead_last->dead_next : &dead_first) = ip;
    dead_last = ip;
}

/* the first of them, some each time (a program may make many) */
void inode_sweep(void)
{
    struct inode *end = dead_last;
    for (int n = 0; n < 16 && dead_first; n++) {
        struct inode *ip = dead_first;
        if (!(dead_first = ip->dead_next))
            dead_last = 0;
        ip->dead = 0;
        inode_reclaim(ip);              /* (back at the end, if still in use) */
        if (ip == end)
            break;
    }
}

/* An inode with no name left and no one holding it (no open file, no
   mapping, no program running it, nothing mounted on it) is freed. A RAM
   directory too, once no inode names it as its directory and no process
   is in it; a disk filesystem's goes with its filesystem. */
void inode_reclaim(struct inode *ip)
{
    if (!ip->heap || ip->nlink || ip->opens || ip->pins || ip->execs || ip->mountpoint || ip->dead)
        return;
    if ((ip->mode & S_IFMT) == S_IFDIR) {
        if (ip->ops || ip->children || ip->kids || ip->cg || ip->autofs)
            return;
        if (procs_at(0, ip)) {
            dead_add(ip);
            return;
        }
    }
    fsn_self(ip, FSN_DELETE_SELF);      /* (a watch added after its last name went) */
    fs_inode_free(ip);
}

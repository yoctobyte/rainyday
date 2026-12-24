/* Rainyday's own interface (not Linux's): /dev/dri-host, through which a
   process serves a DRM device. Clients open /dev/dri/cardN and
   /dev/dri/renderD(128+N) as on Linux; their open, close, ioctl, read and
   mmap come to the server as requests (docs/gpu.md, ticket 0064).

   The server, root or CAP_SYS_ADMIN:
     fd = open("/dev/dri-host", O_RDWR);
     ioctl(fd, DRIHOST_DEVICE, gated_fd);     (optional, first) the card it drives:
                                              its gated device's descriptor (VFIO)
     ioctl(fd, DRIHOST_REGISTER, N);          cardN and renderD(128+N) appear, in
                                              /dev/dri and /sys (class/drm; under
                                              the card's PCI function, as Linux's)
     loop: read(fd, buf, size) gives one struct drihost_req (and, for an
           ioctl, the argument's in-part after it); write(fd, reply, size)
           answers it with a struct drihost_reply (and the data after it).
   A request is open from its read until its reply. While an ioctl's is
   open, DRIHOST_ACCESS reads or writes the calling client's memory (the
   pointers inside DRM's ioctl arguments); at no other time.

   An ioctl's argument: the kernel copies in IOC_SIZE bytes when the
   command's direction has IOC_WRITE, and copies out up to that many from
   the reply's data when it has IOC_READ.

   mmap: the reply's data is a struct drihost_map naming memory the server
   holds itself, by one of its own descriptors: a memfd (or any regular
   file it has open), mapped shared into the client at map.offset; or a
   gated device (VFIO) whose region offset map.offset is mapped: uncached,
   or write-combining at a prefetchable BAR's WC alias (rainyday/vfio_wc.h). The client then sees the same pages the server does.

   Fences, buffers, userptr (as Linux's sync_file, dma-buf and userptr
   BOs; kernel/dev/dribuf.c):
     DRIHOST_FENCE                 a new fence (a sync_file) for the server,
                                   unsignaled; the result is its fd
     DRIHOST_SIGNAL (drihost_signal) signals one of its own (status 0: done)
     DRIHOST_DMABUF (drihost_dmabuf) a dma-buf of its memfd or gated device;
                                   when its last descriptor closes (the
                                   server's own too), a DRIHOST_BUFGONE
                                   request names it. Of kind DRIHOST_OBJECT:
                                   one with no memory (not mapped, size 0),
                                   standing for an object of the server's
                                   that clients pass among themselves and
                                   give back to it (a DRM syncobj's fd)
     DRIHOST_BUFID  (arg: an fd)   which of its buffers that one is (an id)
     DRIHOST_GIVEFD (drihost_fd)   during an open ioctl: one of its fences or
                                   buffers given to the client; the result is
                                   the client's fd (for the ioctl's reply)
     DRIHOST_TAKEFD (drihost_fd)   during an open ioctl: a fence or buffer of
                                   the client's, by its fd there, to the server
     DRIHOST_RESERVEFD (drihost_fd) during an open ioctl: the client's lowest
                                   free descriptor number, kept for a file
                                   to come (Linux's get_unused_fd_flags:
                                   the driver may write the number into
                                   the client's memory first); the result
                                   is the number
     DRIHOST_INSTALLFD (drihost_installfd) during the same ioctl: one of
                                   its fences or buffers given to the
                                   client at that number (fd_install); fd
                                   -1: the number freed (put_unused_fd).
                                   Answering the ioctl frees what is left
     DRIHOST_USERPTR (drihost_userptr) during an open ioctl: that much of
                                   the client's memory, pinned, as a sealed
                                   file of the server's (read-only unless
                                   DRIHOST_USERPTR_WRITE); its pages stay the
                                   client's too
   The console (the kernel's text console, which the device gate took off
   the screen with the card):
     DRIHOST_CONSOLE (drihost_console) the driver's console buffer (what
                                   the card shows while no client sets a
                                   mode: DRM's fbdev buffer), in its gated
                                   device (a region offset, as an mmap's);
                                   32 bits a pixel, x8r8g8b8. The kernel
                                   draws its console there until the
                                   server closes /dev/dri-host.
   Only fences, buffers and objects pass between them; the fds the kernel makes for
   the server are close-on-exec.

   Closing /dev/dri-host ends the service: its fences not yet signaled fail
   (-ENODEV); requests pending and later ones
   fail with ENODEV; a new server may register the same N (a restart). */
#ifndef _RAINYDAY_DRIHOST_H
#define _RAINYDAY_DRIHOST_H
#include <linux/types.h>

#define DRIHOST_OPEN    1       /* a client opened the node: flags (open's), minor */
#define DRIHOST_RELEASE 2       /* its last close (no reply wanted) */
#define DRIHOST_IOCTL   3       /* cmd, arg (its address in the client), size bytes of in-data follow */
#define DRIHOST_READ    4       /* len: the most it wants (DRM's events); reply: the bytes */
#define DRIHOST_MMAP    5       /* offset, len, prot; reply: a struct drihost_map */
#define DRIHOST_BUFGONE 6       /* offset: the id (DRIHOST_BUFID's) of one of the server's
                                   buffers whose last descriptor closed (no reply wanted) */

struct drihost_req {
    __u64 id;                   /* the request's number, for the reply and DRIHOST_ACCESS */
    __u64 client;               /* which open file (the same for all of its requests) */
    __u32 op;                   /* DRIHOST_* */
    __u32 cmd;                  /* an ioctl's command */
    __u64 arg;                  /* an ioctl's argument, as the client gave it */
    __u64 offset, len;          /* read, mmap */
    __u32 size;                 /* bytes of data after this struct */
    __u32 flags;                /* open: its flags; mmap: its prot; ioctl: the file's flags now */
    __s32 pid, uid;             /* the client */
    __u32 minor;                /* the node it opened (N, or 128 + N for the render node) */
    __u32 pad;
};

struct drihost_reply {
    __u64 id;
    __s64 result;               /* >= 0, or -errno */
    __u32 size;                 /* bytes of data after this struct */
    __u32 pad;
};

#define DRIHOST_MAP_FILE  1     /* fd: a regular file (a memfd) the server has open */
#define DRIHOST_MAP_VFIO  2     /* fd: a gated device; offset: its region offset */
#define DRIHOST_OBJECT    3     /* (DRIHOST_DMABUF only) no memory: an object of the server's
                                   (a DRM syncobj), passed and given back only; fd -1,
                                   offset and size 0 */

struct drihost_map {
    __u32 kind;                 /* DRIHOST_MAP_* */
    __s32 fd;                   /* the server's own descriptor */
    __u64 offset;               /* into that file or region */
    __u32 pad[2];               /* (caching: the region offset says it) */
};

struct drihost_access {
    __u64 id;                   /* an open ioctl request */
    __u64 addr;                 /* in the client */
    __u64 buf;                  /* in the server */
    __u64 len;
    __u32 write;                /* 1: buf to the client; 0: the client's to buf */
    __u32 pad;
};

struct drihost_ready {
    __u64 client;
    __u32 events;               /* what poll shows the client now (POLLIN: an event to read; a sound
                                   server says POLLOUT, POLLERR and POLLPRI too, else POLLOUT always) */
    __u32 pad;
};

struct drihost_signal {
    __s32 fd;                   /* a fence of the server's */
    __s32 status;               /* 0: done; -errno: failed */
};

struct drihost_dmabuf {
    __u32 kind;                 /* DRIHOST_MAP_FILE or DRIHOST_MAP_VFIO */
    __s32 fd;                   /* the server's own descriptor */
    __u64 offset, size;         /* page-aligned */
};

#define DRIHOST_FD_CLOEXEC 1

struct drihost_fd {
    __u64 id;                   /* an open ioctl request */
    __s32 fd;                   /* GIVEFD: the server's; TAKEFD: the client's */
    __u32 flags;                /* GIVEFD: DRIHOST_FD_CLOEXEC */
};

struct drihost_installfd {
    __u64 id;                   /* an open ioctl request */
    __s32 fd;                   /* the server's fence or buffer; -1: none */
    __s32 target;               /* the number DRIHOST_RESERVEFD gave */
    __u32 pad[2];
};

#define DRIHOST_USERPTR_WRITE 1

struct drihost_userptr {
    __u64 id;                   /* an open ioctl request */
    __u64 addr, size;           /* in the client, page-aligned */
    __u32 flags;                /* DRIHOST_USERPTR_WRITE */
    __u32 pad;
};

struct drihost_console {
    __s32 fd;                   /* the server's gated device, or its memfd */
    __u32 width, height;        /* pixels */
    __u32 pitch;                /* bytes a row */
    __u32 bpp;                  /* 32 */
    __u32 pad;
    __u64 offset;               /* its region offset (the WC alias: a prefetchable BAR);
                                   in a memfd: page-aligned, the driver shows it when
                                   DRIHOST_DRAWN says the kernel drew (1) */
};

/* (_IO and _IOW written out: the kernel has no <linux/ioctl.h>. Powerpc's and
   MIPS's programs have three bits of direction: none 1, read 2, write 4) */
#if (defined __powerpc__ || defined __mips__) && defined __linux__     /* (the kernel is built for no system) */
#define DRIHOST_IOC_(dir, nr, size) \
    (((dir) == 0 ? 1u << 29 : ((dir) & 1) << 31 | ((dir) & 2) << 29) | ((size) << 16) | (0xDB << 8) | (nr))
#else
#define DRIHOST_IOC_(dir, nr, size) (((dir) << 30) | ((size) << 16) | (0xDB << 8) | (nr))
#endif
#define DRIHOST_REGISTER DRIHOST_IOC_(0u, 1, 0)                     /* _IO(0xDB, 1); arg: N (0..63) */
#define DRIHOST_ACCESS   DRIHOST_IOC_(1u, 2, sizeof(struct drihost_access))   /* _IOW */
#define DRIHOST_READY    DRIHOST_IOC_(1u, 3, sizeof(struct drihost_ready))    /* _IOW */
#define DRIHOST_DEVICE   DRIHOST_IOC_(0u, 4, 0)                     /* _IO; arg: a gated device's fd */
#define DRIHOST_HOTPLUG  DRIHOST_IOC_(0u, 5, 0)                     /* _IO: connectors changed: the
                                                                       card's "change" uevent, HOTPLUG=1 */
#define DRIHOST_FENCE    DRIHOST_IOC_(0u, 6, 0)                     /* _IO */
#define DRIHOST_SIGNAL   DRIHOST_IOC_(1u, 7, sizeof(struct drihost_signal))   /* _IOW */
#define DRIHOST_DMABUF   DRIHOST_IOC_(1u, 8, sizeof(struct drihost_dmabuf))   /* _IOW */
#define DRIHOST_BUFID    DRIHOST_IOC_(0u, 9, 0)                     /* _IO; arg: a buffer's fd */
#define DRIHOST_GIVEFD   DRIHOST_IOC_(1u, 10, sizeof(struct drihost_fd))      /* _IOW */
#define DRIHOST_TAKEFD   DRIHOST_IOC_(1u, 11, sizeof(struct drihost_fd))      /* _IOW */
#define DRIHOST_USERPTR  DRIHOST_IOC_(1u, 12, sizeof(struct drihost_userptr)) /* _IOW */
#define DRIHOST_CONSOLE  DRIHOST_IOC_(1u, 13, sizeof(struct drihost_console)) /* _IOW */
#define DRIHOST_RESERVEFD DRIHOST_IOC_(1u, 14, sizeof(struct drihost_fd))     /* _IOW */

/* Other devices served the same way (ticket 0089: a USB camera's or sound
   card's class driver): instead of DRIHOST_REGISTER,
     ioctl(fd, DRIHOST_REGISTER_KIND, &(struct drihost_register){ kind, n })
   n: the number wanted, or DRIHOST_ANY: the lowest free (the result).
     DRIHOST_KIND_VIDEO  /dev/videoN (81:N; group video, 27): V4L2's
     DRIHOST_KIND_SOUND  card N: /dev/snd/controlCN (116:N*32),
                         pcmCND0p (116:N*32+16), pcmCND0c (116:N*32+24)
                         (group audio, 18): ALSA's, without dynamic minors
   Before it, optionally (/sys as Linux's: the card or videoN under the USB
   interface, devices/usb/BUS-PORT/BUS-PORT:C.I, so udev names it by its
   vendor and model):
     ioctl(fd, DRIHOST_USBDEVICE, &(struct drihost_usbdevice){ usbfd, ifnum })
   usbfd: the server's own open of the device's /dev/bus/usb/BBB/DDD.
   The request's minor is the node's. These nodes go when the server's
   file closes (a device unplugged); a DRM card's stay for its next server.
   Allowed when the file's opener had CAP_SYS_ADMIN, or it was made by
     fd = ioctl(fd, DRIHOST_NEW, O_NONBLOCK | O_CLOEXEC)
   through one that was: a confined driver (no capability left, no /dev
   in its root) makes one per device as they come, as TTYHOST_NEW. */
#define DRIHOST_KIND_DRM   0
#define DRIHOST_KIND_VIDEO 1
#define DRIHOST_KIND_SOUND 2
#define DRIHOST_ANY 0xFFFFFFFFu
struct drihost_register {
    __u32 kind;
    __u32 n;
};
#define DRIHOST_REGISTER_KIND DRIHOST_IOC_(1u, 18, sizeof(struct drihost_register))  /* _IOW */
struct drihost_usbdevice {
    __s32 fd;
    __u32 ifnum;
};
#define DRIHOST_USBDEVICE DRIHOST_IOC_(1u, 19, sizeof(struct drihost_usbdevice))     /* _IOW */
#define DRIHOST_NEW      DRIHOST_IOC_(0u, 17, 0)                    /* _IO; arg: O_NONBLOCK, O_CLOEXEC */
#define DRIHOST_INSTALLFD DRIHOST_IOC_(1u, 15, sizeof(struct drihost_installfd)) /* _IOW */
#define DRIHOST_DRAWN    DRIHOST_IOC_(0u, 16, 0)                              /* _IO */

#endif

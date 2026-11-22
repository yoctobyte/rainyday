/* Rainyday's own interface (not Linux's): /dev/dri-host, through which a
   process serves a DRM device. Clients open /dev/dri/cardN and
   /dev/dri/renderD(128+N) as on Linux; their open, close, ioctl, read and
   mmap come to the server as requests (docs/gpu.md, ticket 0064).

   The server, root or CAP_SYS_ADMIN:
     fd = open("/dev/dri-host", O_RDWR);
     ioctl(fd, DRIHOST_REGISTER, N);          cardN and renderD(128+N) appear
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
   gated device (VFIO) whose region offset map.offset is mapped, uncached
   or write-combining. The client then sees the same pages the server does.

   Closing /dev/dri-host ends the service: requests pending and later ones
   fail with ENODEV; a new server may register the same N (a restart). */
#ifndef _RAINYDAY_DRIHOST_H
#define _RAINYDAY_DRIHOST_H
#include <linux/types.h>

#define DRIHOST_OPEN    1       /* a client opened the node: flags (open's), minor */
#define DRIHOST_RELEASE 2       /* its last close (no reply wanted) */
#define DRIHOST_IOCTL   3       /* cmd, arg (its address in the client), size bytes of in-data follow */
#define DRIHOST_READ    4       /* len: the most it wants (DRM's events); reply: the bytes */
#define DRIHOST_MMAP    5       /* offset, len, prot; reply: a struct drihost_map */

struct drihost_req {
    __u64 id;                   /* the request's number, for the reply and DRIHOST_ACCESS */
    __u64 client;               /* which open file (the same for all of its requests) */
    __u32 op;                   /* DRIHOST_* */
    __u32 cmd;                  /* an ioctl's command */
    __u64 arg;                  /* an ioctl's argument, as the client gave it */
    __u64 offset, len;          /* read, mmap */
    __u32 size;                 /* bytes of data after this struct */
    __u32 flags;                /* open: its flags; mmap: its prot */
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
#define DRIHOST_MAP_WC    1     /* (cache) write-combining; else uncached (VFIO only) */

struct drihost_map {
    __u32 kind;                 /* DRIHOST_MAP_* */
    __s32 fd;                   /* the server's own descriptor */
    __u64 offset;               /* into that file or region */
    __u32 cache;
    __u32 pad;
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
    __u32 events;               /* what poll shows the client now (POLLIN: an event to read) */
    __u32 pad;
};

/* (_IO and _IOW written out: the kernel has no <linux/ioctl.h>) */
#define DRIHOST_IOC_(dir, nr, size) (((dir) << 30) | ((size) << 16) | (0xDB << 8) | (nr))
#define DRIHOST_REGISTER DRIHOST_IOC_(0u, 1, 0)                     /* _IO(0xDB, 1); arg: N (0..63) */
#define DRIHOST_ACCESS   DRIHOST_IOC_(1u, 2, sizeof(struct drihost_access))   /* _IOW */
#define DRIHOST_READY    DRIHOST_IOC_(1u, 3, sizeof(struct drihost_ready))    /* _IOW */

#endif

/* Rainyday uapi: <linux/nbd.h>, network block devices (kernel/dev/nbd.c): a
   disk whose sectors a process serves over a socket. Its server hands the
   kernel one end (NBD_SET_SOCK), sets the size, then sits in NBD_DO_IT
   until the device is let go; the kernel sends requests down the socket
   and the server answers each. Numbers and layouts are Linux's (facts of
   its ABI, see PROVENANCE.md); the words are ours. Only what Rainyday
   implements is defined. All fields on the wire are big-endian. */
#ifndef RAINYDAY_UAPI_LINUX_NBD_H
#define RAINYDAY_UAPI_LINUX_NBD_H

#include <linux/types.h>
#include <sys/ioctl.h>                  /* _IO */

#define NBD_SET_SOCK        _IO(0xab, 0)        /* the socket (a descriptor) */
#define NBD_SET_BLKSIZE     _IO(0xab, 1)        /* a power of two, 512..4096 */
#define NBD_SET_SIZE        _IO(0xab, 2)        /* in bytes */
#define NBD_DO_IT           _IO(0xab, 3)        /* serve: returns when it is over */
#define NBD_CLEAR_SOCK      _IO(0xab, 4)
#define NBD_CLEAR_QUE       _IO(0xab, 5)
#define NBD_SET_SIZE_BLOCKS _IO(0xab, 7)        /* in blocks of NBD_SET_BLKSIZE */
#define NBD_DISCONNECT      _IO(0xab, 8)
#define NBD_SET_TIMEOUT     _IO(0xab, 9)        /* seconds (kept, not enforced) */
#define NBD_SET_FLAGS       _IO(0xab, 10)

/* NBD_SET_FLAGS */
#define NBD_FLAG_HAS_FLAGS  (1 << 0)
#define NBD_FLAG_READ_ONLY  (1 << 1)
#define NBD_FLAG_SEND_FLUSH (1 << 2)

/* request types */
#define NBD_CMD_READ  0
#define NBD_CMD_WRITE 1
#define NBD_CMD_DISC  2                 /* the device goes: no reply */
#define NBD_CMD_FLUSH 3

#define NBD_REQUEST_MAGIC 0x25609513
#define NBD_REPLY_MAGIC   0x67446698

/* kernel to server; a write's data follows */
struct nbd_request {
    __be32 magic;
    __be32 type;
    char handle[8];                     /* the reply carries it back */
    __be64 from;                        /* byte offset */
    __be32 len;                         /* bytes */
} __attribute__((packed));

/* server to kernel; a read's data follows */
struct nbd_reply {
    __be32 magic;
    __be32 error;                       /* 0, or an errno */
    char handle[8];
};

#endif

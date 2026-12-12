/* uvc: USB Video Class cameras as V4L2 capture devices (uvc.h; ticket
   0089). The camera's descriptors give its formats (MJPEG, uncompressed
   YUY2/NV12), their frame sizes and intervals, and the streaming
   interface's alternate settings; a program's V4L2 calls come through
   /dev/dri-host as requests and are answered here:
     QUERYCAP, ENUM_FMT, G/S/TRY_FMT, ENUM_FRAMESIZES, ENUM_FRAMEINTERVALS,
     G/S_PARM, ENUMINPUT, G/S_INPUT, REQBUFS, QUERYBUF, QBUF, DQBUF,
     STREAMON, STREAMOFF, and mmap of the buffers (one memfd of ours,
     the client mapping the same pages), poll (DRIHOST_READY).
   Streaming: the UVC probe and commit (the format, frame and interval
   chosen; the camera says the most a payload and a frame can be), the
   smallest alternate setting whose isochronous packets hold a payload
   (or the bulk endpoint), then each payload's header (FID, EOF, ERR)
   cuts the stream into frames, filled into the queued buffers in order.
   A DQBUF with none done waits (its request stays open) unless the
   program opened the node O_NONBLOCK. Controls (brightness and the
   like): none yet (QUERYCTRL says so). One program streams at a time. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <linux/videodev2.h>
#include <rainyday/drihost.h>
#include "uvc.h"

#define MAX_FMT 4
#define MAX_FRAME 16
#define MAX_IVAL 8
#define MAX_ALT 16
#define MAX_BUF 8
#define MAX_CLIENT 8
#define MAX_WAIT 8
#define ISO_PK 32                       /* packets a transfer (4 ms at high speed) */
#define ISO_URBS 5                      /* (as Linux's uvcvideo. More does not fit: NetBSD's xhci rings
                                           hold 256 TRBs an endpoint, and 8 x 64 packets never started) */

struct frame {
    int index, w, h;
    uint32_t maxbuf;                    /* dwMaxVideoFrameBufferSize (uncompressed: w*h*bpp) */
    uint32_t def;                       /* the default interval (100 ns) */
    int nival;                          /* 0: continuous min, max, step */
    uint32_t ival[MAX_IVAL];
};

struct format {
    int index;
    uint32_t fourcc;                    /* V4L2's */
    int bpp;                            /* uncompressed: bits a pixel; MJPEG 0 */
    int nframe;
    struct frame f[MAX_FRAME];
};

struct alt {
    int alt, ep, size;                  /* its iso IN endpoint, bytes a (micro)frame */
    uint8_t desc[7];
};

struct buf {
    uint32_t off, used, seq, flags;
    int state;                          /* B_FREE (the program's), B_QUEUED, B_DONE, B_FILLING */
    struct timespec ts;
};
enum { B_FREE, B_QUEUED, B_DONE, B_FILLING };

struct waiter {
    uint64_t id, client;
};

struct cam {
    struct usbdev *u;
    int host, num;                      /* /dev/videoN's server file, N */
    char name[64], bus[32];
    int uvc;                            /* bcdUVC */
    int vc_if, vs_if, ep;               /* the interfaces; the streaming endpoint */
    int bulk;                           /* the stream is on a bulk endpoint */
    uint8_t bulk_desc[7];
    int nfmt;
    struct format fmt[MAX_FMT];
    int nalt;
    struct alt alt[MAX_ALT];
    /* the chosen format */
    int cf, cfr;                        /* fmt[cf].f[cfr] */
    uint32_t ival;
    /* buffers */
    int memfd;
    uint8_t *mem;
    uint32_t bufsz;
    int nbuf;
    struct buf b[MAX_BUF];
    uint64_t owner;                     /* the client streaming (REQBUFS's) */
    int streaming, fid, active;         /* active: the buffer being filled, or -1 */
    uint32_t seq, payload;
    int cur_alt;                        /* the streaming setting chosen (0: bulk) */
    long iso_err0;                      /* usbdev_iso_errors at STREAMON */
    uint32_t bad;                       /* frames in error this stream */
    uint32_t torn;                      /* MJPEG frames without their start or end marker */
    int dropping;                       /* a frame lost its start: skip to the next */
    struct waiter wait[MAX_WAIT];
    int nwait;
    struct { uint64_t id; int nonblock; } client[MAX_CLIENT];
    int ready;                          /* DRIHOST_READY's POLLIN told */
};

static struct cam *cams[UVC_MAX];
static int factory = -1;

int uvc_preopen(void)
{
    if (factory < 0)
        factory = open("/dev/dri-host", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    return factory < 0 ? -1 : 0;
}

static struct cam *by_dev(struct usbdev *u)
{
    for (int i = 0; i < UVC_MAX; i++)
        if (cams[i] && cams[i]->u == u)
            return cams[i];
    return 0;
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* the descriptors: the control and streaming interfaces, the formats and
   frames (the streaming interface's setting 0), its other settings' iso
   endpoints; 0 if it is no camera we can drive */
static int parse(struct cam *c, const uint8_t *d, int len)
{
    int cur_if = -1, cur_alt = 0, cls = 0, sub = 0;
    struct format *f = 0;
    c->vc_if = c->vs_if = -1;
    for (int at = 0; at + 2 <= len && d[at] >= 2 && at + d[at] <= len; at += d[at]) {
        const uint8_t *p = d + at;
        int n = p[0];
        if (p[1] == 4 && n >= 9) {
            cur_if = p[2];
            cur_alt = p[3];
            cls = p[5];
            sub = p[6];
            if (cls == 14 && sub == 1 && c->vc_if < 0)
                c->vc_if = cur_if;
            if (cls == 14 && sub == 2 && c->vs_if < 0)
                c->vs_if = cur_if;
            f = cur_if == c->vs_if ? f : 0;
            continue;
        }
        if (cls != 14)
            continue;
        if (p[1] == 0x24 && sub == 1 && cur_if == c->vc_if && n >= 5 && p[2] == 1)
            c->uvc = le16(p + 3);                       /* VC_HEADER: bcdUVC */
        if (p[1] == 0x24 && sub == 2 && cur_if == c->vs_if && cur_alt == 0) {
            if (p[2] == 1 && n >= 7)                    /* VS_INPUT_HEADER: its endpoint */
                c->ep = p[6];
            else if ((p[2] == 4 && n >= 27) || (p[2] == 6 && n >= 11)) {   /* FORMAT_UNCOMPRESSED, _MJPEG */
                f = 0;
                if (c->nfmt >= MAX_FMT)
                    continue;
                uint32_t cc = 0;
                if (p[2] == 6)
                    cc = V4L2_PIX_FMT_MJPEG;
                else if (!memcmp(p + 5, "YUY2", 4))
                    cc = V4L2_PIX_FMT_YUYV;
                else if (!memcmp(p + 5, "NV12", 4))
                    cc = V4L2_PIX_FMT_NV12;
                if (!cc)
                    continue;           /* (a format we do not name: left out) */
                f = &c->fmt[c->nfmt++];
                memset(f, 0, sizeof *f);
                f->index = p[3];
                f->fourcc = cc;
                f->bpp = p[2] == 4 ? p[21] : 0;
            } else if ((p[2] == 5 || p[2] == 7) && f && n >= 26 && f->nframe < MAX_FRAME) {   /* FRAME_* */
                struct frame *fr = &f->f[f->nframe];
                int t = p[25];
                if (n < 26 + 4 * (t ? t : 3))
                    continue;
                fr->index = p[3];
                fr->w = le16(p + 5);
                fr->h = le16(p + 7);
                fr->maxbuf = le32(p + 17);
                fr->def = le32(p + 21);
                fr->nival = t > MAX_IVAL ? MAX_IVAL : t;
                for (int i = 0; i < (t ? fr->nival : 3); i++)
                    fr->ival[i] = le32(p + 26 + 4 * i);
                if (f->bpp)
                    fr->maxbuf = (uint32_t)(fr->w * fr->h * f->bpp / 8);
                f->nframe++;
            }
        }
        if (p[1] == 5 && n >= 7 && cur_if == c->vs_if && (p[2] & 0x80)) {
            if ((p[3] & 3) == 1 && cur_alt > 0 && c->nalt < MAX_ALT) {   /* iso IN */
                struct alt *a = &c->alt[c->nalt++];
                a->alt = cur_alt;
                a->ep = p[2];
                a->size = (le16(p + 4) & 0x7FF) * (1 + ((p[5] >> 3) & 3));
                memcpy(a->desc, p, 7);
            } else if ((p[3] & 3) == 2 && cur_alt == 0) {                 /* bulk IN */
                c->bulk = 1;
                memcpy(c->bulk_desc, p, 7);
            }
        }
    }
    int frames = 0;
    for (int i = 0; i < c->nfmt; i++)
        frames += c->fmt[i].nframe;
    return c->vc_if >= 0 && c->vs_if >= 0 && frames > 0 && (c->nalt > 0 || c->bulk);
}

static uint32_t sizeimage(struct cam *c, int fi, int fri)
{
    struct format *f = &c->fmt[fi];
    struct frame *fr = &f->f[fri];
    if (f->fourcc == V4L2_PIX_FMT_NV12)
        return (uint32_t)(fr->w * fr->h * 3 / 2);
    return f->bpp ? (uint32_t)(fr->w * fr->h * f->bpp / 8) : fr->maxbuf;
}

static void fill_pix(struct cam *c, int fi, int fri, struct v4l2_pix_format *pix)
{
    struct format *f = &c->fmt[fi];
    struct frame *fr = &f->f[fri];
    memset(pix, 0, sizeof *pix);
    pix->width = (uint32_t)fr->w;
    pix->height = (uint32_t)fr->h;
    pix->pixelformat = f->fourcc;
    pix->field = V4L2_FIELD_NONE;
    pix->bytesperline = f->fourcc == V4L2_PIX_FMT_YUYV ? (uint32_t)fr->w * 2 : f->fourcc == V4L2_PIX_FMT_NV12 ? (uint32_t)fr->w : 0;
    pix->sizeimage = sizeimage(c, fi, fri);
    pix->colorspace = f->fourcc == V4L2_PIX_FMT_MJPEG ? V4L2_COLORSPACE_JPEG : V4L2_COLORSPACE_SRGB;
}

/* the frame of format fourcc nearest w x h */
static int nearest(struct cam *c, uint32_t fourcc, int w, int h, int *fi, int *fri)
{
    int best = -1;
    long bd = 0;
    for (int i = 0; i < c->nfmt; i++) {
        if (c->fmt[i].fourcc != fourcc)
            continue;
        for (int k = 0; k < c->fmt[i].nframe; k++) {
            long d = labs((long)c->fmt[i].f[k].w - w) + labs((long)c->fmt[i].f[k].h - h);
            if (best < 0 || d < bd) {
                best = 1;
                bd = d;
                *fi = i;
                *fri = k;
            }
        }
    }
    if (best < 0) {                     /* (a format it has not: its first) */
        *fi = 0;
        *fri = 0;
    }
    return 0;
}

/* ---- answering ---- */

static void reply(struct cam *c, uint64_t id, long result, const void *data, uint32_t size)
{
    char out[sizeof(struct drihost_reply) + 512];
    struct drihost_reply r = { id, result, size, 0 };
    if (size > 512)
        size = r.size = 0;
    memcpy(out, &r, sizeof r);
    if (size)
        memcpy(out + sizeof r, data, size);
    if (write(c->host, out, sizeof r + size) < 0 && errno != ENOENT)
        fprintf(stderr, "usbhid: video%d: a reply: %s\n", c->num, strerror(errno));
}

static void tell_ready(struct cam *c)
{
    int any = 0;
    for (int i = 0; i < c->nbuf; i++)
        any |= c->b[i].state == B_DONE;
    if (any == c->ready || !c->owner)
        return;
    struct drihost_ready rd = { c->owner, any ? POLLIN : 0, 0 };
    ioctl(c->host, DRIHOST_READY, &rd);
    c->ready = any;
}

static void fill_buf(struct cam *c, int i, struct v4l2_buffer *b)
{
    memset(b, 0, sizeof *b);
    b->index = (uint32_t)i;
    b->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b->memory = V4L2_MEMORY_MMAP;
    b->m.offset = c->b[i].off;
    b->length = c->bufsz;
    b->field = V4L2_FIELD_NONE;
    b->bytesused = c->b[i].state == B_DONE ? c->b[i].used : 0;
    b->sequence = c->b[i].seq;
    b->flags = c->b[i].flags | V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC |
               (c->b[i].state == B_QUEUED ? V4L2_BUF_FLAG_QUEUED : c->b[i].state == B_DONE ? V4L2_BUF_FLAG_DONE : 0);
    b->timestamp.tv_sec = c->b[i].ts.tv_sec;
    b->timestamp.tv_usec = c->b[i].ts.tv_nsec / 1000;
    b->flags |= V4L2_BUF_FLAG_MAPPED;
}

/* the oldest done buffer to a DQBUF (its request id): 1, or 0 if none */
static int dequeue(struct cam *c, uint64_t id)
{
    int best = -1;
    for (int i = 0; i < c->nbuf; i++)
        if (c->b[i].state == B_DONE && (best < 0 || c->b[i].seq < c->b[best].seq))
            best = i;
    if (best < 0)
        return 0;
    struct v4l2_buffer b;
    fill_buf(c, best, &b);
    b.flags &= ~(uint32_t)V4L2_BUF_FLAG_DONE;
    c->b[best].state = B_FREE;
    reply(c, id, 0, &b, sizeof b);
    tell_ready(c);
    return 1;
}

static void free_bufs(struct cam *c)
{
    if (c->mem)
        munmap(c->mem, (size_t)c->bufsz * (size_t)c->nbuf);
    if (c->memfd >= 0)
        close(c->memfd);
    c->mem = 0;
    c->memfd = -1;
    c->nbuf = 0;
    c->active = -1;
}

static void fail_waiters(struct cam *c, long err)
{
    for (int i = 0; i < c->nwait; i++)
        reply(c, c->wait[i].id, err, 0, 0);
    c->nwait = 0;
}

/* the probe and commit: format, frame, interval agreed; the payload and
   frame sizes the camera says; 0, or -errno */
static int negotiate(struct cam *c, uint32_t *payload, uint32_t *framesz)
{
    int plen = c->uvc >= 0x150 ? 48 : c->uvc >= 0x110 ? 34 : 26;
    uint8_t pr[48];
    memset(pr, 0, sizeof pr);
    put16(pr, 1);                       /* bmHint: the interval kept */
    pr[2] = (uint8_t)c->fmt[c->cf].index;
    pr[3] = (uint8_t)c->fmt[c->cf].f[c->cfr].index;
    put32(pr + 4, c->ival);
    if (usbdev_control(c->u, 0x21, 0x01, 0x0100, c->vs_if, pr, plen) < 0 ||   /* SET_CUR probe */
        usbdev_control(c->u, 0xA1, 0x81, 0x0100, c->vs_if, pr, plen) < 0)     /* GET_CUR probe */
        return -EIO;
    if (usbdev_control(c->u, 0x21, 0x01, 0x0200, c->vs_if, pr, plen) < 0)     /* SET_CUR commit */
        return -EIO;
    *framesz = le32(pr + 18);
    *payload = le32(pr + 22);
    return 0;
}

static void stream_off(struct cam *c)
{
    if (!c->streaming)
        return;
    usbdev_stream_stop(c->u, c->ep);
    if (!c->bulk)
        usbdev_set_interface(c->u, c->vs_if, 0);
    printf("usbhid: video%d: stream off: %u frames, %u in error, %u torn, %ld iso packets in error\n", c->num, c->seq,
           c->bad, c->torn, usbdev_iso_errors(c->u) - c->iso_err0);
    c->streaming = 0;
    c->active = -1;
    for (int i = 0; i < c->nbuf; i++)
        c->b[i].state = B_FREE;         /* (as Linux: all back to the program) */
    fail_waiters(c, -EINVAL);
    tell_ready(c);
}

static int stream_on(struct cam *c)
{
    uint32_t payload = 0, framesz = 0;
    int r = negotiate(c, &payload, &framesz);
    if (r < 0)
        return r;
    c->fid = -1;
    c->active = -1;
    c->dropping = 0;
    c->seq = 0;                         /* (as Linux: each stream counts from 0) */
    c->bad = 0;
    c->torn = 0;
    c->iso_err0 = usbdev_iso_errors(c->u);
    if (c->bulk) {
        if (!payload || payload > 65536)
            payload = 65536;
        c->ep = c->bulk_desc[2];
        if (usbdev_bulk_in_stream(c->u, c->bulk_desc, 0, (int)payload) < 0)
            return -EIO;
    } else {
        struct alt *a = 0;
        for (int i = 0; i < c->nalt; i++)       /* the smallest that holds a payload */
            if (c->alt[i].size >= (int)payload && (!a || c->alt[i].size < a->size))
                a = &c->alt[i];
        for (int i = 0; !a && i < c->nalt; i++) /* (none: the biggest) */
            if (!a || c->alt[i].size > a->size)
                a = &c->alt[i];
        if (!a || usbdev_set_interface(c->u, c->vs_if, a->alt) < 0)
            return -EIO;
        c->ep = a->ep;
        c->cur_alt = a->alt;
        printf("usbhid: video%d: %.4s %dx%d: payload %u, frame %u; setting %d (%d bytes a microframe)\n", c->num,
               (const char *)&c->fmt[c->cf].fourcc, c->fmt[c->cf].f[c->cfr].w, c->fmt[c->cf].f[c->cfr].h, payload,
               framesz, a->alt, a->size);
        if (usbdev_iso_in_stream(c->u, a->desc, ISO_PK, ISO_URBS) < 0) {
            usbdev_set_interface(c->u, c->vs_if, 0);
            return errno == ENOSYS ? -ENOSYS : -EIO;
        }
    }
    c->payload = payload;
    c->streaming = 1;
    return 0;
}

static int client_nonblock(struct cam *c, uint64_t id)
{
    for (int i = 0; i < MAX_CLIENT; i++)
        if (c->client[i].id == id)
            return c->client[i].nonblock;
    return 0;
}

static long do_ioctl(struct cam *c, const struct drihost_req *q, void *a, uint32_t *outsize, int *deferred)
{
    *outsize = _IOC_SIZE(q->cmd);
    switch (q->cmd) {
    case VIDIOC_QUERYCAP: {
        struct v4l2_capability *cap = a;
        memset(cap, 0, sizeof *cap);
        snprintf((char *)cap->driver, sizeof cap->driver, "uvcvideo");
        snprintf((char *)cap->card, sizeof cap->card, "%.31s", c->name);
        snprintf((char *)cap->bus_info, sizeof cap->bus_info, "%s", c->bus);
        cap->version = 0x060000;
        cap->device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;
        cap->capabilities = cap->device_caps | V4L2_CAP_DEVICE_CAPS;
        return 0;
    }
    case VIDIOC_ENUM_FMT: {
        struct v4l2_fmtdesc *d = a;
        if (d->type != V4L2_BUF_TYPE_VIDEO_CAPTURE || d->index >= (uint32_t)c->nfmt)
            return -EINVAL;
        struct format *f = &c->fmt[d->index];
        uint32_t idx = d->index;
        memset(d, 0, sizeof *d);
        d->index = idx;
        d->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        d->pixelformat = f->fourcc;
        d->flags = f->fourcc == V4L2_PIX_FMT_MJPEG ? V4L2_FMT_FLAG_COMPRESSED : 0;
        snprintf((char *)d->description, sizeof d->description, "%s",
                 f->fourcc == V4L2_PIX_FMT_MJPEG ? "Motion-JPEG" : f->fourcc == V4L2_PIX_FMT_YUYV ? "YUYV 4:2:2" : "Y/UV 4:2:0");
        return 0;
    }
    case VIDIOC_G_FMT: case VIDIOC_S_FMT: case VIDIOC_TRY_FMT: {
        struct v4l2_format *f = a;
        if (f->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
            return -EINVAL;
        int fi = c->cf, fri = c->cfr;
        if (q->cmd != VIDIOC_G_FMT)
            nearest(c, f->fmt.pix.pixelformat, (int)f->fmt.pix.width, (int)f->fmt.pix.height, &fi, &fri);
        if (q->cmd == VIDIOC_S_FMT) {
            if (c->streaming || (c->nbuf && c->owner && c->owner != q->client))
                return -EBUSY;
            c->cf = fi;
            c->cfr = fri;
            c->ival = c->fmt[fi].f[fri].def;
        }
        fill_pix(c, fi, fri, &f->fmt.pix);
        return 0;
    }
    case VIDIOC_ENUM_FRAMESIZES: {
        struct v4l2_frmsizeenum *s = a;
        for (int i = 0; i < c->nfmt; i++)
            if (c->fmt[i].fourcc == s->pixel_format) {
                if (s->index >= (uint32_t)c->fmt[i].nframe)
                    return -EINVAL;
                s->type = V4L2_FRMSIZE_TYPE_DISCRETE;
                s->discrete.width = (uint32_t)c->fmt[i].f[s->index].w;
                s->discrete.height = (uint32_t)c->fmt[i].f[s->index].h;
                return 0;
            }
        return -EINVAL;
    }
    case VIDIOC_ENUM_FRAMEINTERVALS: {
        struct v4l2_frmivalenum *v = a;
        for (int i = 0; i < c->nfmt; i++)
            for (int k = 0; c->fmt[i].fourcc == v->pixel_format && k < c->fmt[i].nframe; k++) {
                struct frame *fr = &c->fmt[i].f[k];
                if ((uint32_t)fr->w != v->width || (uint32_t)fr->h != v->height)
                    continue;
                if (fr->nival) {
                    if (v->index >= (uint32_t)fr->nival)
                        return -EINVAL;
                    v->type = V4L2_FRMIVAL_TYPE_DISCRETE;
                    v->discrete.numerator = fr->ival[v->index];
                    v->discrete.denominator = 10000000;
                } else {
                    if (v->index)
                        return -EINVAL;
                    v->type = V4L2_FRMIVAL_TYPE_STEPWISE;
                    v->stepwise.min = (struct v4l2_fract){ fr->ival[0], 10000000 };
                    v->stepwise.max = (struct v4l2_fract){ fr->ival[1], 10000000 };
                    v->stepwise.step = (struct v4l2_fract){ fr->ival[2] ? fr->ival[2] : 1, 10000000 };
                }
                return 0;
            }
        return -EINVAL;
    }
    case VIDIOC_G_PARM: case VIDIOC_S_PARM: {
        struct v4l2_streamparm *p = a;
        if (p->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
            return -EINVAL;
        if (q->cmd == VIDIOC_S_PARM && !c->streaming && p->parm.capture.timeperframe.denominator) {
            struct frame *fr = &c->fmt[c->cf].f[c->cfr];
            uint64_t want = (uint64_t)p->parm.capture.timeperframe.numerator * 10000000ull /
                            p->parm.capture.timeperframe.denominator;
            uint32_t best = fr->def;
            if (fr->nival) {
                for (int i = 0; i < fr->nival; i++)
                    if (llabs((long long)fr->ival[i] - (long long)want) < llabs((long long)best - (long long)want))
                        best = fr->ival[i];
            } else {
                best = want < fr->ival[0] ? fr->ival[0] : want > fr->ival[1] ? fr->ival[1] : (uint32_t)want;
            }
            c->ival = best;
        }
        memset(&p->parm, 0, sizeof p->parm);
        p->parm.capture.capability = V4L2_CAP_TIMEPERFRAME;
        p->parm.capture.timeperframe.numerator = c->ival;
        p->parm.capture.timeperframe.denominator = 10000000;
        p->parm.capture.readbuffers = 0;
        return 0;
    }
    case VIDIOC_ENUMINPUT: {
        struct v4l2_input *in = a;
        if (in->index)
            return -EINVAL;
        memset(in, 0, sizeof *in);
        snprintf((char *)in->name, sizeof in->name, "Camera 1");
        in->type = V4L2_INPUT_TYPE_CAMERA;
        return 0;
    }
    case VIDIOC_G_INPUT:
        *(int *)a = 0;
        return 0;
    case VIDIOC_S_INPUT:
        return *(int *)a == 0 ? 0 : -EINVAL;
    case VIDIOC_REQBUFS: {
        struct v4l2_requestbuffers *r = a;
        if (r->type != V4L2_BUF_TYPE_VIDEO_CAPTURE || r->memory != V4L2_MEMORY_MMAP)
            return -EINVAL;
        if (c->owner && c->owner != q->client && c->nbuf)
            return -EBUSY;
        if (c->streaming)
            return -EBUSY;
        free_bufs(c);
        c->owner = r->count ? q->client : 0;
        uint32_t n = r->count > MAX_BUF ? MAX_BUF : r->count;
        if (n) {
            uint32_t sz = (sizeimage(c, c->cf, c->cfr) + 4095) & ~4095u;
            c->memfd = (int)syscall(SYS_memfd_create, "uvc", MFD_CLOEXEC);
            if (c->memfd < 0 || ftruncate(c->memfd, (off_t)sz * n) < 0)
                return -ENOMEM;
            c->mem = mmap(0, (size_t)sz * n, PROT_READ | PROT_WRITE, MAP_SHARED, c->memfd, 0);
            if (c->mem == MAP_FAILED) {
                c->mem = 0;
                free_bufs(c);
                return -ENOMEM;
            }
            c->bufsz = sz;
            c->nbuf = (int)n;
            for (uint32_t i = 0; i < n; i++)
                c->b[i] = (struct buf){ i * sz, 0, 0, 0, B_FREE, { 0, 0 } };
        }
        r->count = n;
        r->capabilities = V4L2_BUF_CAP_SUPPORTS_MMAP;
        return 0;
    }
    case VIDIOC_QUERYBUF: case VIDIOC_QBUF: case VIDIOC_DQBUF: {
        struct v4l2_buffer *b = a;
        if (b->type != V4L2_BUF_TYPE_VIDEO_CAPTURE || (q->cmd != VIDIOC_DQBUF && b->index >= (uint32_t)c->nbuf))
            return -EINVAL;
        if (q->cmd == VIDIOC_QUERYBUF) {
            fill_buf(c, (int)b->index, b);
            return 0;
        }
        if (c->owner != q->client)
            return -EBUSY;
        if (q->cmd == VIDIOC_QBUF) {
            if (c->b[b->index].state != B_FREE)
                return -EINVAL;
            c->b[b->index].state = B_QUEUED;
            c->b[b->index].flags = 0;
            fill_buf(c, (int)b->index, b);
            return 0;
        }
        if (dequeue(c, q->id)) {
            *deferred = 1;              /* (answered there) */
            return 0;
        }
        if (!c->streaming)
            return -EINVAL;
        if (client_nonblock(c, q->client))
            return -EAGAIN;
        if (c->nwait >= MAX_WAIT)
            return -EBUSY;
        c->wait[c->nwait++] = (struct waiter){ q->id, q->client };
        *deferred = 1;                  /* (answered when a frame is done) */
        return 0;
    }
    case VIDIOC_STREAMON: case VIDIOC_STREAMOFF:
        if (*(int *)a != V4L2_BUF_TYPE_VIDEO_CAPTURE)
            return -EINVAL;
        if (c->owner != q->client)
            return -EBUSY;
        *outsize = 0;
        if (q->cmd == VIDIOC_STREAMOFF) {
            stream_off(c);
            return 0;
        }
        if (c->streaming)
            return 0;
        if (!c->nbuf)
            return -EINVAL;
        return stream_on(c);
    case VIDIOC_QUERYCTRL: case VIDIOC_QUERY_EXT_CTRL: case VIDIOC_QUERYMENU:
    case VIDIOC_G_CTRL: case VIDIOC_S_CTRL: case VIDIOC_G_EXT_CTRLS: case VIDIOC_S_EXT_CTRLS:
    case VIDIOC_TRY_EXT_CTRLS:
        return -EINVAL;                 /* (no controls yet) */
    }
    return -ENOTTY;
}

static void client_gone(struct cam *c, uint64_t id)
{
    for (int i = 0; i < MAX_CLIENT; i++)
        if (c->client[i].id == id)
            c->client[i].id = 0;
    if (c->owner == id) {
        stream_off(c);
        free_bufs(c);
        c->owner = 0;
        c->ready = 0;
    }
    for (int i = 0; i < c->nwait;)      /* (its waits: none can be open now, but be sure) */
        if (c->wait[i].client == id)
            c->wait[i] = c->wait[--c->nwait];
        else
            i++;
}

void uvc_serve(int fd)
{
    struct cam *c = 0;
    for (int i = 0; i < UVC_MAX; i++)
        if (cams[i] && cams[i]->host == fd)
            c = cams[i];
    if (!c)
        return;
    static char buf[sizeof(struct drihost_req) + 1024];
    for (int k = 0; k < 32; k++) {
        long n = read(c->host, buf, sizeof buf);
        if (n < (long)sizeof(struct drihost_req))
            return;                     /* (EAGAIN: none left) */
        struct drihost_req q;
        memcpy(&q, buf, sizeof q);
        switch (q.op) {
        case DRIHOST_OPEN: {
            int i = 0;
            while (i < MAX_CLIENT && c->client[i].id)
                i++;
            if (i == MAX_CLIENT) {
                reply(c, q.id, -EBUSY, 0, 0);
                break;
            }
            c->client[i].id = q.client;
            c->client[i].nonblock = (q.flags & O_NONBLOCK) != 0;
            reply(c, q.id, 0, 0, 0);
            break;
        }
        case DRIHOST_RELEASE:
            client_gone(c, q.client);
            break;
        case DRIHOST_IOCTL: {
            uint8_t arg[512];
            memset(arg, 0, sizeof arg);
            uint32_t in = q.size < sizeof arg ? q.size : (uint32_t)sizeof arg;
            memcpy(arg, buf + sizeof q, in);
            if (_IOC_SIZE(q.cmd) > sizeof arg) {
                reply(c, q.id, -ENOTTY, 0, 0);
                break;
            }
            uint32_t out = 0;
            int deferred = 0;
            long r = do_ioctl(c, &q, arg, &out, &deferred);
            if (!deferred)
                reply(c, q.id, r, arg, r < 0 || !(_IOC_DIR(q.cmd) & _IOC_READ) ? 0 : out);
            break;
        }
        case DRIHOST_MMAP: {
            struct drihost_map m = { DRIHOST_MAP_FILE, c->memfd, q.offset, { 0, 0 } };
            if (c->memfd < 0 || q.offset % c->bufsz || q.offset + q.len > (uint64_t)c->bufsz * (uint64_t)c->nbuf)
                reply(c, q.id, -EINVAL, 0, 0);
            else
                reply(c, q.id, 0, &m, sizeof m);
            break;
        }
        default:
            reply(c, q.id, -EINVAL, 0, 0);
        }
    }
}

int uvc_fds(struct pollfd *p, int max)
{
    int n = 0;
    for (int i = 0; i < UVC_MAX && n < max; i++)
        if (cams[i]) {
            p[n].fd = cams[i]->host;
            p[n].events = POLLIN;
            p[n].revents = 0;
            n++;
        }
    return n;
}

/* ---- the stream ---- */

static void frame_done(struct cam *c)
{
    struct buf *b = &c->b[c->active];
    c->active = -1;
    if (!b->used) {
        b->state = B_QUEUED;            /* (nothing in it: used again) */
        return;
    }
    uint32_t want = sizeimage(c, c->cf, c->cfr);
    if (c->fmt[c->cf].bpp && b->used != want)
        b->flags |= V4L2_BUF_FLAG_ERROR;        /* (an uncompressed frame short or long) */
    if (c->fmt[c->cf].fourcc == V4L2_PIX_FMT_MJPEG) {
        const uint8_t *m = c->mem + b->off;
        uint32_t e = b->used;
        while (e > 2 && m[e - 1] == 0)
            e--;
        if (e < 4 || m[0] != 0xFF || m[1] != 0xD8 || m[e - 2] != 0xFF || m[e - 1] != 0xD9) {
            c->torn++;
            if (c->torn <= 3)
                printf("usbhid: video%d: frame %u torn: %u bytes, starts %02x%02x, ends %02x%02x\n", c->num, c->seq,
                       b->used, m[0], m[1], m[e - 2], m[e - 1]);
        }
    }
    if (b->flags & V4L2_BUF_FLAG_ERROR)
        c->bad++;
    clock_gettime(CLOCK_MONOTONIC, &b->ts);
    b->seq = c->seq++;
    b->state = B_DONE;
    if (c->nwait) {
        uint64_t id = c->wait[0].id;
        memmove(c->wait, c->wait + 1, sizeof c->wait[0] * (size_t)--c->nwait);
        dequeue(c, id);
    }
    tell_ready(c);
}

int uvc_report(struct usbdev *u, int ep, const uint8_t *p, int len)
{
    struct cam *c = by_dev(u);
    if (!c || ep != c->ep)
        return 0;
    if (!c->streaming || len < 2 || p[0] < 2 || p[0] > len)
        return 1;
    int hl = p[0], info = p[1], fid = info & 1;
    if (c->active >= 0 && c->fid >= 0 && fid != c->fid)
        frame_done(c);                  /* (the FID turned: the last one ended without EOF) */
    c->fid = fid;
    if (info & 0x40) {                  /* ERR: this frame is lost */
        if (c->active >= 0)
            c->b[c->active].flags |= V4L2_BUF_FLAG_ERROR;
    }
    if (c->active < 0 && len > hl) {
        for (int i = 0; i < c->nbuf; i++)
            if (c->b[i].state == B_QUEUED) {
                c->active = i;
                c->b[i].used = 0;
                c->b[i].flags = 0;
                c->b[i].state = B_FILLING;
                break;
            }
    }
    if (c->active >= 0 && len > hl) {
        struct buf *b = &c->b[c->active];
        uint32_t n = (uint32_t)(len - hl);
        if (b->used + n > c->bufsz) {
            n = c->bufsz - b->used;
            b->flags |= V4L2_BUF_FLAG_ERROR;
        }
        memcpy(c->mem + b->off + b->used, p + hl, n);
        b->used += n;
    }
    if ((info & 2) && c->active >= 0)  /* EOF */
        frame_done(c);
    return 1;
}

/* ---- devices ---- */

int uvc_attach(struct usbdev *u)
{
    int len;
    const uint8_t *d = usbdev_config_desc(u, &len);
    int slot = 0;
    while (slot < UVC_MAX && cams[slot])
        slot++;
    if (slot == UVC_MAX || factory < 0)
        return 0;
    struct cam *c = calloc(1, sizeof *c);
    if (!c)
        return 0;
    c->u = u;
    c->memfd = -1;
    c->active = -1;
    if (!parse(c, d, len)) {
        free(c);
        return 0;
    }
    const uint8_t *dd = usbdev_device_desc(u);
    if (usbdev_string(u, dd[15], c->name, sizeof c->name) <= 0)
        snprintf(c->name, sizeof c->name, "UVC Camera (%04x:%04x)", le16(dd + 8), le16(dd + 10));
    snprintf(c->bus, sizeof c->bus, "usb-rainyday-%d", usbdev_port(u));
    c->cf = 0;
    c->cfr = 0;
    c->ival = c->fmt[0].f[0].def;
    c->host = ioctl(factory, DRIHOST_NEW, O_NONBLOCK | O_CLOEXEC);
    struct drihost_register r = { DRIHOST_KIND_VIDEO, DRIHOST_ANY };
    if (c->host >= 0 && usbdev_kernel_fd(u) >= 0 && c->vc_if >= 0) {   /* (/sys under the device) */
        struct drihost_usbdevice ud = { usbdev_kernel_fd(u), (unsigned)c->vc_if };
        ioctl(c->host, DRIHOST_USBDEVICE, &ud);
    }
    long n = c->host < 0 ? -1 : ioctl(c->host, DRIHOST_REGISTER_KIND, &r);
    if (n < 0) {
        fprintf(stderr, "usbhid: port %d: %s: no /dev/video node: %s\n", usbdev_port(u), c->name, strerror(errno));
        if (c->host >= 0)
            close(c->host);
        free(c);
        return 0;
    }
    c->num = (int)n;
    cams[slot] = c;
    char what[160];
    int k = 0;
    for (int i = 0; i < c->nfmt && k < (int)sizeof what - 40; i++) {
        struct format *f = &c->fmt[i];
        struct frame *big = &f->f[0];
        for (int j = 1; j < f->nframe; j++)
            if (f->f[j].w * f->f[j].h > big->w * big->h)
                big = &f->f[j];
        k += snprintf(what + k, sizeof what - (size_t)k, "%s%.4s up to %dx%d", i ? ", " : "",
                      (const char *)&f->fourcc, big->w, big->h);
    }
    printf("usbhid: port %d: camera %s (UVC %x.%02x; %s; %s), video%d\n", usbdev_port(u), c->name, c->uvc >> 8,
           c->uvc & 0xFF, what, c->bulk ? "bulk" : "isochronous", c->num);
    return 1;
}

void uvc_detach(struct usbdev *u)
{
    struct cam *c = by_dev(u);
    if (!c)
        return;
    c->streaming = 0;                   /* (the device is gone: no stopping it) */
    fail_waiters(c, -ENODEV);
    free_bufs(c);
    close(c->host);                     /* (the node goes; its programs get ENODEV) */
    printf("usbhid: port %d: video%d gone\n", usbdev_port(u), c->num);
    for (int i = 0; i < UVC_MAX; i++)
        if (cams[i] == c)
            cams[i] = 0;
    free(c);
}

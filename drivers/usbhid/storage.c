/* storage: see storage.h. Written from the USB Mass Storage Class
   Bulk-Only Transport specification (1.0: the CBW and CSW, reset
   recovery, Get Max LUN) and the SCSI commands every USB disk answers
   (SPC and SBC: INQUIRY, TEST UNIT READY, REQUEST SENSE, READ CAPACITY 10
   and 16, MODE SENSE 6, READ and WRITE 10 and 16, SYNCHRONIZE CACHE 10).
   Each logical unit is a disk of its own (a card reader's slots); one
   whose medium is not there waits, and removable ones are asked about
   once a second whether theirs came, went or changed (a disk then goes
   and comes back). Block sizes 512 to 4096 (a request not on block
   boundaries is read, changed and written back at its edges); CDs and
   DVDs (2048) read-only. */
#define _GNU_SOURCE
#include "storage.h"
#include "../lib/nbdkeeper.h"
#include <errno.h>
#include <linux/nbd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* data per SCSI command, as Linux's usb-storage: 240 sectors (120 KiB;
   some sticks fail with more), 2048 (1 MiB) on SuperSpeed */
#define CHUNK_HS (240 * 512)
#define CHUNK_SS (2048 * 512)
/* a command's data in transfers of at most this: every host controller's
   bounce buffer (lib's xhci, ehci, ohci, uhci: BULK_BUF); more was refused
   whole, and each write over 64 KiB failed (0176) */
#define BULK_PIECE 65536
/* how long (ms) each stage of a command may take, as Linux's sd: a disk that
   spins up, a stick that moves its blocks about, a busy host under a VM hold
   a write for many seconds and are well. (It was 5 s for the status, and one
   slow write an I/O error.) Before it is a disk of ours, 5 s: something that
   never answers must not hold up the keyboard's enumeration. */
#define RW_MS 30000
#define ASK_MS 5000
#define TRIES 5                         /* of a command whose transport failed (as many as Linux's sd) */
#define CBW_SIG 0x43425355u             /* "USBC" */
#define CSW_SIG 0x53425355u             /* "USBS" */

struct disk {
    struct usbdev *u;
    int iface, ep_in, ep_out, lun;
    uint32_t tag;
    uint32_t chunk;                     /* the most data per command (CHUNK_HS or CHUNK_SS) */
    int removable;                      /* INQUIRY's RMB: asked about its medium */
    int type;                           /* the SCSI peripheral type */
    int online;                         /* a medium, and a block device for it */
    long long next_poll;                /* (ms) */
    uint64_t blocks;
    uint32_t bsize;
    int ro;
    int fd;                             /* our end of the nbd's socket; -1: closed */
    int nbd;
    uint8_t *buf;                       /* a request's data */
    size_t buf_len;
    uint8_t block[4096];                /* an edge block, read and written back */
    char name[48];
    int said;                           /* failures reported */
};

static struct disk *disks[STORAGE_MAX];

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put_le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static void put_be(uint8_t *p, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * (n - 1 - i)));
}

static void msleep(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, 0);
}

static long long now_ms(void);

/* the device out of a muddle: Bulk-Only Mass Storage Reset, both pipes
   cleared; 0, or -1: it does not even answer that */
static int reset_recovery(struct disk *d)
{
    int r = usbdev_control(d->u, 0x21, 0xFF, 0, d->iface, 0, 0) < 0 ? -1 : 0;
    if (usbdev_clear_halt(d->u, d->ep_in) < 0)
        r = -1;
    if (usbdev_clear_halt(d->u, d->ep_out) < 0)
        r = -1;
    return r;
}

/* the transport failed at a stage begun at t: said, the device reset: -1,
   or -2 (it is past that) */
static int broken(struct disk *d, const uint8_t *cdb, const char *stage, long long t)
{
    long long took = now_ms() - t;
    int r = reset_recovery(d);
    if (d->said < 20) {
        d->said++;
        fprintf(stderr, "usbhid: storage %s: command %02x: %s failed after %lld ms; %s\n", d->name, cdb[0], stage, took,
                r < 0 ? "a reset did not help" : "reset");
    }
    return r < 0 ? -2 : -1;
}

/* one command: 0 passed, 1 failed (check condition), <0 the transport
   failed (-1: reset, it may be asked again; -2: no use); *residue: what of
   len was not moved */
static int bot(struct disk *d, const uint8_t *cdb, int cdb_len, int in, uint8_t *data, uint32_t len,
               uint32_t *residue)
{
    uint8_t cbw[31], csw[13];
    int stalled, ms = d->online ? RW_MS : ASK_MS;
    long long t = now_ms();
    memset(cbw, 0, sizeof cbw);
    put_le32(cbw, CBW_SIG);
    put_le32(cbw + 4, ++d->tag);
    put_le32(cbw + 8, len);
    cbw[12] = in ? 0x80 : 0;
    cbw[13] = (uint8_t)d->lun;
    cbw[14] = (uint8_t)cdb_len;
    memcpy(cbw + 15, cdb, (size_t)cdb_len);
    if (usbdev_bulk(d->u, d->ep_out, cbw, 31, ms, &stalled) != 31)
        return broken(d, cdb, "sending it", t);
    int ep = in ? d->ep_in : d->ep_out;
    for (uint32_t done = 0; done < len;) {
        int k = len - done > BULK_PIECE ? BULK_PIECE : (int)(len - done);
        t = now_ms();
        int r = usbdev_bulk(d->u, ep, data + done, k, RW_MS, &stalled);
        if (r < 0 && stalled) {
            usbdev_clear_halt(d->u, ep);        /* (then the status says why) */
            break;
        }
        if (r < 0)
            return broken(d, cdb, "its data", t);
        done += (uint32_t)r;
        if (r < k)
            break;                      /* (short: the device has no more) */
    }
    t = now_ms();
    int r = usbdev_bulk(d->u, d->ep_in, csw, 13, ms, &stalled);
    if (r < 0 && stalled) {
        usbdev_clear_halt(d->u, d->ep_in);
        r = usbdev_bulk(d->u, d->ep_in, csw, 13, ms, &stalled);
    }
    if (r != 13 || le32(csw) != CSW_SIG || le32(csw + 4) != d->tag || csw[12] > 1)
        return broken(d, cdb, r < 0 ? "its status" : "its status (a phase error, or nonsense)", t);
    *residue = le32(csw + 8);
    return csw[12];
}

/* a command, and its sense when it fails (key, additional sense code) */
static int scsi_r(struct disk *d, const uint8_t *cdb, int n, int in, void *data, uint32_t len, int *key, int *asc,
                  uint32_t *residue)
{
    int r = bot(d, cdb, n, in, data, len, residue);
    *key = *asc = 0;
    if (r == 1) {
        uint8_t rs[6] = { 0x03, 0, 0, 0, 18, 0 }, sense[18];
        uint32_t ignore;
        memset(sense, 0, sizeof sense);
        if (bot(d, rs, 6, 1, sense, 18, &ignore) == 0) {
            *key = sense[2] & 15;
            *asc = sense[12];
        }
    }
    return r;
}

static int scsi(struct disk *d, const uint8_t *cdb, int n, int in, void *data, uint32_t len, int *key, int *asc)
{
    uint32_t residue;
    return scsi_r(d, cdb, n, in, data, len, key, asc, &residue);
}

/* n blocks at lba, through buf; 0 or an errno */
static int rw_blocks(struct disk *d, uint64_t lba, uint32_t n, uint8_t *buf, int write)
{
    if (lba + n > d->blocks || lba + n < lba)
        return EINVAL;
    uint8_t cdb[16];
    memset(cdb, 0, sizeof cdb);
    int len;
    if (lba + n <= 0xFFFFFFFFu && n <= 0xFFFF) {
        cdb[0] = write ? 0x2A : 0x28;   /* WRITE(10), READ(10) */
        put_be(cdb + 2, lba, 4);
        put_be(cdb + 7, n, 2);
        len = 10;
    } else {
        cdb[0] = write ? 0x8A : 0x88;   /* WRITE(16), READ(16) */
        put_be(cdb + 2, lba, 8);
        put_be(cdb + 10, n, 4);
        len = 16;
    }
    for (int tries = 0, attention = 0; tries < TRIES;) {
        int key, asc;
        uint32_t residue;
        int r = scsi_r(d, cdb, len, !write, buf, n * d->bsize, &key, &asc, &residue);
        if (r == 0 && residue == 0)
            return 0;
        if (r == 0)
            return EIO;                 /* (fewer bytes than blocks) */
        if (r == -1)
            tries++;                    /* (reset: the same blocks again do no harm) */
        else if (r < 0 || key != 6 || attention++)      /* (unit attention: once more) */
            return EIO;
    }
    return EIO;
}

/* len bytes at byte offset off; 0 or an errno */
static int disk_rw(struct disk *d, uint64_t off, uint8_t *buf, uint64_t len, int write)
{
    uint32_t bs = d->bsize;
    if (write && d->ro)
        return EPERM;
    if (off + len > d->blocks * bs || off + len < off)
        return EINVAL;
    while (len) {
        uint64_t lba = off / bs;
        uint32_t in = (uint32_t)(off % bs);
        if (in || len < bs) {           /* an edge: part of a block */
            uint32_t k = bs - in < len ? bs - in : (uint32_t)len;
            int e = rw_blocks(d, lba, 1, d->block, 0);
            if (e)
                return e;
            if (write) {
                memcpy(d->block + in, buf, k);
                if ((e = rw_blocks(d, lba, 1, d->block, 1)))
                    return e;
            } else {
                memcpy(buf, d->block + in, k);
            }
            off += k, buf += k, len -= k;
            continue;
        }
        uint64_t n = len / bs;
        if (n > d->chunk / bs)
            n = d->chunk / bs;
        int e = rw_blocks(d, lba, (uint32_t)n, buf, write);
        if (e)
            return e;
        off += n * bs, buf += n * bs, len -= n * bs;
    }
    return 0;
}

/* what it holds in its cache, to the medium; 0 or an errno */
static int flush(struct disk *d)
{
    uint8_t sync[10] = { 0x35, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    int key, asc;
    for (int tries = 0, attention = 0; tries < TRIES;) {
        int r = scsi(d, sync, 10, 0, 0, 0, &key, &asc);
        if (r == 0 || (r == 1 && key == 5))
            return 0;                   /* (a disk without a cache may refuse it) */
        if (r == -1)
            tries++;
        else if (r < 0 || key != 6 || attention++)
            return EIO;
    }
    return EIO;
}

static void trim(char *s, const uint8_t *from, int n)
{
    memcpy(s, from, (size_t)n);
    s[n] = 0;
    for (int i = n - 1; i >= 0 && (s[i] == ' ' || !s[i]); i--)
        s[i] = 0;
    for (int i = 0; s[i]; i++)
        if (s[i] < 32 || s[i] > 126)
            s[i] = '?';
}

/* what the unit is: its name, type, whether removable; 0, or -1 (not a disk) */
static int identify(struct disk *d)
{
    int key, asc;
    uint8_t b[36];
    uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    memset(b, 0, sizeof b);
    if (scsi(d, inquiry, 6, 1, b, 36, &key, &asc) != 0) {
        fprintf(stderr, "usbhid: storage: unit %d: no INQUIRY answer\n", d->lun);
        return -1;
    }
    d->type = b[0] & 0x1F;
    d->removable = (b[1] & 0x80) != 0;
    char vendor[9], product[17];
    trim(vendor, b + 8, 8);
    trim(product, b + 16, 16);
    snprintf(d->name, sizeof d->name, "%s%s%s", vendor, vendor[0] ? " " : "", product);
    if ((b[0] >> 5) != 0 || (d->type != 0 && d->type != 5 && d->type != 7 && d->type != 0x0E)) {
        fprintf(stderr, "usbhid: storage: %s: SCSI device type %d (qualifier %d) is not a disk\n", d->name, d->type,
                b[0] >> 5);
        return -1;
    }
    return 0;
}

/* its medium there and ready, its size: 0; 1: no medium (or not ready);
   -1: it failed. tries: TEST UNIT READYs, 100 ms apart */
static int ready(struct disk *d, int tries)
{
    int key = 0, asc = 0, r = -1;
    uint8_t b[192];
    uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
    for (int i = 0; i < tries; i++) {
        if ((r = scsi(d, tur, 6, 0, 0, 0, &key, &asc)) <= 0)
            break;
        if ((key == 2 && asc == 0x3A) || (key == 5 && asc == 0x25))
            return 1;                   /* (medium not present; or the unit not there without one, as QEMU's
                                           usb-bot says of an empty drive) */
        if (i + 1 < tries)
            msleep(100);
    }
    if (r < 0)
        return -1;
    if (r != 0)
        return 1;
    uint8_t rc10[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    if (scsi(d, rc10, 10, 1, b, 8, &key, &asc) != 0)
        return 1;
    uint64_t last = be32(b);
    d->bsize = be32(b + 4);
    if (last == 0xFFFFFFFFu) {          /* 2 TiB or more: READ CAPACITY(16) */
        uint8_t rc16[16] = { 0x9E, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0 };
        if (scsi(d, rc16, 16, 1, b, 32, &key, &asc) != 0)
            return 1;
        last = (uint64_t)be32(b) << 32 | be32(b + 4);
        d->bsize = be32(b + 8);
    }
    d->blocks = last + 1;
    if (d->bsize < 512 || d->bsize > 4096 || (d->bsize & (d->bsize - 1))) {
        fprintf(stderr, "usbhid: storage: %s: blocks of %u bytes\n", d->name, d->bsize);
        return -1;
    }
    d->ro = d->type == 5 || d->type == 7;               /* (optical: read-only here) */
    uint8_t ms[6] = { 0x1A, 0, 0x3F, 0, 192, 0 };       /* MODE SENSE(6): the write-protect bit */
    if (!d->ro && scsi(d, ms, 6, 1, b, 192, &key, &asc) == 0)
        d->ro = (b[2] & 0x80) != 0;
    return 0;
}

/* a block device for its medium */
static void go_online(struct disk *d)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0)
        return;
    d->nbd = nbdkeeper_attach(sv[0], d->blocks * d->bsize, d->bsize, d->ro);
    close(sv[0]);
    if (d->nbd < 0) {
        fprintf(stderr, "usbhid: port %d: storage %s: no block device: %s\n", usbdev_port(d->u), d->name,
                strerror(-d->nbd));
        close(sv[1]);
        return;
    }
    d->fd = sv[1];
    d->online = 1;
    printf("usbhid: port %d: storage %s (unit %d), %llu MiB in blocks of %u%s, as nbd%d\n", usbdev_port(d->u),
           d->name, d->lun, (unsigned long long)(d->blocks * d->bsize >> 20), d->bsize, d->ro ? ", read-only" : "",
           d->nbd);
}

static void go_offline(struct disk *d, const char *why)
{
    if (!d->online)
        return;
    if (d->fd >= 0)
        close(d->fd);                   /* (first: whatever it still asks fails at once) */
    d->fd = -1;
    nbdkeeper_detach(d->nbd);
    printf("usbhid: port %d: storage nbd%d gone (%s)\n", usbdev_port(d->u), d->nbd, why);
    d->nbd = -1;
    d->online = 0;
}

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int storage_attach(struct usbdev *u)
{
    int len;
    const uint8_t *c = usbdev_config_desc(u, &len);
    const uint8_t *ifd = 0, *in = 0, *out = 0, *in_c = 0, *out_c = 0;
    for (int at = 0; at + 2 <= len && c[at] >= 2 && at + c[at] <= len; at += c[at]) {
        const uint8_t *p = c + at;
        if (p[1] == 4) {
            if (ifd && in && out)
                break;                  /* (the first storage interface) */
            /* class 8, alternate setting 0; SCSI (6) or the SFF ones (2, 5) over Bulk-Only (0x50) */
            ifd = p[0] >= 9 && p[3] == 0 && p[5] == 8 && (p[6] == 6 || p[6] == 2 || p[6] == 5) && p[7] == 0x50 ? p : 0;
            in = out = 0;
        } else if (p[1] == 5 && ifd && p[0] >= 7 && (p[3] & 3) == 2) {
            /* its SuperSpeed companion: whole (6 bytes at least) and within the configuration (0038) */
            int k = at + p[0];
            const uint8_t *comp = k + 2 <= len && c[k + 1] == 0x30 && c[k] >= 6 && k + c[k] <= len ? c + k : 0;
            if (p[2] & 0x80)
                in = p, in_c = comp;
            else
                out = p, out_c = comp;
        }
    }
    if (!ifd || !in || !out)
        return 0;
    if (usbdev_bulk_open(u, in, in_c) < 0 || usbdev_bulk_open(u, out, out_c) < 0) {
        fprintf(stderr, "usbhid: port %d: storage: its endpoints\n", usbdev_port(u));
        return 1;
    }
    uint8_t max_lun = 0;
    if (usbdev_control(u, 0xA1, 0xFE, 0, ifd[2], &max_lun, 1) < 0 || max_lun > 15)
        max_lun = 0;                    /* (Get Max LUN: a stall means one) */
    for (int lun = 0; lun <= max_lun; lun++) {
        int slot = 0;
        while (slot < STORAGE_MAX && disks[slot])
            slot++;
        struct disk *d = slot < STORAGE_MAX ? calloc(1, sizeof *d) : 0;
        if (!d)
            break;
        d->u = u;
        d->iface = ifd[2];
        d->ep_in = in[2];
        d->ep_out = out[2];
        d->lun = lun;
        d->chunk = usbdev_speed(u) >= 4 ? CHUNK_SS : CHUNK_HS;
        d->fd = d->nbd = -1;
        if (identify(d) < 0) {
            free(d);
            continue;
        }
        disks[slot] = d;
        int r = ready(d, 30);           /* (up to about 3 s: spinning up, or a unit attention) */
        if (r == 0)
            go_online(d);
        else if (d->removable)
            printf("usbhid: port %d: storage %s (unit %d): no medium yet\n", usbdev_port(u), d->name, lun);
        else
            fprintf(stderr, "usbhid: port %d: storage %s (unit %d): not ready\n", usbdev_port(u), d->name, lun);
        d->next_poll = now_ms() + 1000;
    }
    return 1;
}

void storage_detach(struct usbdev *u)
{
    for (int i = 0; i < STORAGE_MAX; i++) {
        struct disk *d = disks[i];
        if (!d || d->u != u)
            continue;
        go_offline(d, "unplugged");
        free(d->buf);
        free(d);
        disks[i] = 0;
    }
}

void storage_tick(void)
{
    long long t = now_ms();
    for (int i = 0; i < STORAGE_MAX; i++) {
        struct disk *d = disks[i];
        if (!d || !d->removable || t < d->next_poll)
            continue;
        d->next_poll = t + 1000;
        if (!d->online) {
            if (ready(d, 1) == 0)
                go_online(d);
            continue;
        }
        uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
        int key, asc;
        int r = scsi(d, tur, 6, 0, 0, 0, &key, &asc);
        if (r == 1 && (key == 2 || (key == 5 && asc == 0x25)))
            go_offline(d, "medium removed");    /* (not ready; or, QEMU's, the unit not there) */
        else if (r == 1 && key == 6 && asc == 0x28) {
            go_offline(d, "medium changed");            /* (the new one: on the next tick) */
            d->next_poll = t;
        } else if (r < 0)
            go_offline(d, "not answering");
    }
}

int storage_fds(struct pollfd *p, int max)
{
    int n = 0;
    for (int i = 0; i < STORAGE_MAX && n < max; i++)
        if (disks[i] && disks[i]->fd >= 0) {
            p[n].fd = disks[i]->fd;
            p[n].events = POLLIN;
            p[n].revents = 0;
            n++;
        }
    return n;
}

static int full(int fd, void *b, size_t n, int wr)
{
    for (size_t k = 0; k < n;) {
        ssize_t r = wr ? write(fd, (char *)b + k, n - k) : read(fd, (char *)b + k, n - k);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        k += (size_t)r;
    }
    return 0;
}

static void hang_up(struct disk *d)
{
    close(d->fd);
    d->fd = -1;
}

void storage_serve(int fd)
{
    struct disk *d = 0;
    for (int i = 0; i < STORAGE_MAX && !d; i++)
        if (disks[i] && disks[i]->fd == fd)
            d = disks[i];
    if (!d)
        return;
    uint8_t q[28], rep[16];
    ssize_t got = recv(fd, q, sizeof q, MSG_DONTWAIT | MSG_PEEK);
    if (got < 0 && (errno == EAGAIN || errno == EINTR))
        return;                         /* (not ours to read yet) */
    if (got <= 0 || full(fd, q, sizeof q, 0) < 0 || be32(q) != NBD_REQUEST_MAGIC) {
        hang_up(d);                     /* (the kernel let go of it) */
        return;
    }
    uint32_t type = be32(q + 4) & 0xFFFF, len = be32(q + 24);
    uint64_t from = (uint64_t)be32(q + 16) << 32 | be32(q + 20);
    if (type == NBD_CMD_DISC) {
        hang_up(d);
        return;
    }
    if ((type == NBD_CMD_READ || type == NBD_CMD_WRITE) && len > d->buf_len) {
        if (len > (32u << 20)) {
            hang_up(d);
            return;
        }
        free(d->buf);
        d->buf_len = 0;
        if (!(d->buf = malloc(len))) {
            hang_up(d);
            return;
        }
        d->buf_len = len;
    }
    uint32_t err = 0;
    if (type == NBD_CMD_WRITE) {
        if (full(fd, d->buf, len, 0) < 0) {
            hang_up(d);
            return;
        }
        err = (uint32_t)disk_rw(d, from, d->buf, len, 1);
    } else if (type == NBD_CMD_READ) {
        err = (uint32_t)disk_rw(d, from, d->buf, len, 0);
    } else if (type == NBD_CMD_FLUSH) {
        err = (uint32_t)flush(d);
    } else {
        err = EINVAL;
    }
    put_be(rep, NBD_REPLY_MAGIC, 4);
    put_be(rep + 4, err, 4);
    memcpy(rep + 8, q + 8, 8);
    if (full(fd, rep, sizeof rep, 1) < 0 || (type == NBD_CMD_READ && !err && full(fd, d->buf, len, 1) < 0))
        hang_up(d);
}

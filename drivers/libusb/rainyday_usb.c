/* libusb-1.0's backend for Rainyday (ticket 0080, route A): USB devices
   as rumpusb serves them (drivers/rumpusb: NetBSD's USB stack, a process
   that owns the controller) over its socket, /run/rumpusb.sock
   (RUMPUSB_SOCKET: another). drivers/lib/rpusb.h has what is said.

   It goes in libusb's tree as libusb/os/rainyday_usb.c, built in place of
   linux_usbfs.c and linux_netlink.c (drivers/libusb/build.sh): programs
   that use libusb (lsusb, rtl-sdr, libmirisdr, ...) work unchanged.

   A device opened is two connections: requests (configuration,
   interfaces, ...) answered in turn, and its transfers, submitted on the
   second and completed on it in any order: that one is the handle's event
   source, read by libusb's event loop (handle_events).

   Not here (yet): hotplug (the list is read anew at each
   libusb_get_device_list), kernel-driver detaching (no kernel
   drivers: rumpusb has them all), and cancelling one transfer alone
   (NetBSD aborts the endpoint: all queued there end as cancelled). */
#include "config.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "libusbi.h"
#include "rpusb.h"

struct rd_device_priv {
    uint32_t id;
    uint8_t config;                     /* the active configuration (as listed) */
    uint32_t desclen;
    unsigned char *desc;                /* the device descriptor, then every configuration's */
};

struct rd_handle_priv {
    int req, ev;                        /* the connections (-1: none) */
    int ev_added;
    usbi_mutex_t req_lock, ev_lock;     /* one request answered at a time; one message written */
    struct list_head inflight;          /* the transfers submitted, not yet completed */
};

struct rd_transfer_priv {
    struct list_head list;
    int queued;
};

static int rd_connect(struct libusb_context *ctx)
{
    const char *path = getenv("RUMPUSB_SOCKET");
    struct sockaddr_un a;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path && *path ? path : RPUSB_SOCKET);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        usbi_dbg(ctx, "rumpusb: %s: %s", a.sun_path, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int rd_read(int fd, void *buf, size_t n)
{
    for (size_t got = 0; got < n;) {
        ssize_t r = read(fd, (char *)buf + got, n - got);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static int rd_write(int fd, const void *buf, size_t n)
{
    for (size_t put = 0; put < n;) {
        ssize_t r = send(fd, (const char *)buf + put, n - put, MSG_NOSIGNAL);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            return -1;
        }
        put += (size_t)r;
    }
    return 0;
}

/* rpusb's status as libusb's error */
static int rd_err(int st)
{
    switch (st) {
    case 0: return LIBUSB_SUCCESS;
    case RPUSB_E_INVAL: return LIBUSB_ERROR_INVALID_PARAM;
    case RPUSB_E_NODEV: return LIBUSB_ERROR_NO_DEVICE;
    case RPUSB_E_NOTFOUND: return LIBUSB_ERROR_NOT_FOUND;
    case RPUSB_E_BUSY: return LIBUSB_ERROR_BUSY;
    case RPUSB_E_TIMEOUT: return LIBUSB_ERROR_TIMEOUT;
    case RPUSB_E_OVERFLOW: return LIBUSB_ERROR_OVERFLOW;
    case RPUSB_E_PIPE: return LIBUSB_ERROR_PIPE;
    case RPUSB_E_NOMEM: return LIBUSB_ERROR_NO_MEM;
    case -12: return LIBUSB_ERROR_NOT_SUPPORTED;
    default: return LIBUSB_ERROR_IO;
    }
}

/* one request and its answer (status; *a0; reply data, malloc'd, in *data) */
static int rd_call(int fd, uint32_t op, uint32_t a0, uint32_t a1, uint32_t *ra0, void **data, uint32_t *dlen)
{
    struct rpusb_hdr h;
    memset(&h, 0, sizeof h);
    h.magic = RPUSB_MAGIC;
    h.op = op;
    h.arg[0] = a0;
    h.arg[1] = a1;
    if (rd_write(fd, &h, sizeof h) < 0 || rd_read(fd, &h, sizeof h) < 0 || h.magic != RPUSB_MAGIC
        || h.len > RPUSB_MAX_PAYLOAD)
        return LIBUSB_ERROR_NO_DEVICE;
    void *p = NULL;
    if (h.len) {
        if (!(p = malloc(h.len)))
            return LIBUSB_ERROR_NO_MEM;
        if (rd_read(fd, p, h.len) < 0) {
            free(p);
            return LIBUSB_ERROR_NO_DEVICE;
        }
    }
    if (ra0)
        *ra0 = h.arg[0];
    if (data) {
        *data = p;
        *dlen = h.len;
    } else
        free(p);
    return rd_err(h.status);
}

static int rd_hcall(struct libusb_device_handle *handle, uint32_t op, uint32_t a0, uint32_t a1, uint32_t *ra0)
{
    struct rd_handle_priv *hp = usbi_get_device_handle_priv(handle);
    usbi_mutex_lock(&hp->req_lock);
    int r = hp->req < 0 ? LIBUSB_ERROR_NO_DEVICE : rd_call(hp->req, op, a0, a1, ra0, NULL, NULL);
    usbi_mutex_unlock(&hp->req_lock);
    return r;
}

static int rd_get_device_list(struct libusb_context *ctx, struct discovered_devs **discdevs)
{
    int fd = rd_connect(ctx);
    if (fd < 0)
        return LIBUSB_SUCCESS;          /* (no rumpusb: no devices) */
    void *list = NULL;
    uint32_t len = 0;
    int r = rd_call(fd, RPUSB_LIST, 0, 0, NULL, &list, &len);
    close(fd);
    if (r < 0)
        return r;
    for (uint32_t off = 0; off + sizeof(struct rpusb_dev) <= len;) {
        struct rpusb_dev d;
        memcpy(&d, (char *)list + off, sizeof d);
        const unsigned char *desc = (const unsigned char *)list + off + sizeof d;
        off += sizeof d + d.desclen;
        if (off > len || d.desclen < LIBUSB_DT_DEVICE_SIZE)
            break;
        /* (the session: the bus and address, and rumpusb's id, which a
           device gets anew when it comes back) */
        unsigned long session = ((unsigned long)d.bus << 24) | ((unsigned long)d.addr << 16) | d.id;
        struct libusb_device *dev = usbi_get_device_by_session_id(ctx, session);
        if (!dev) {
            dev = usbi_alloc_device(ctx, session);
            if (!dev) {
                r = LIBUSB_ERROR_NO_MEM;
                break;
            }
            struct rd_device_priv *dp = usbi_get_device_priv(dev);
            dp->id = d.id;
            dp->desclen = d.desclen;
            if (!(dp->desc = malloc(d.desclen))) {
                libusb_unref_device(dev);
                r = LIBUSB_ERROR_NO_MEM;
                break;
            }
            memcpy(dp->desc, desc, d.desclen);
            dev->bus_number = d.bus;
            dev->device_address = d.addr;
            dev->port_number = d.port;
            dev->speed = (enum libusb_speed)d.speed;
            memcpy(&dev->device_descriptor, desc, LIBUSB_DT_DEVICE_SIZE);
            usbi_localize_device_descriptor(&dev->device_descriptor);
            if (usbi_sanitize_device(dev) < 0) {
                libusb_unref_device(dev);
                continue;
            }
        }
        struct rd_device_priv *dp = usbi_get_device_priv(dev);
        dp->config = d.config;
        if (!discovered_devs_append(*discdevs, dev))
            r = LIBUSB_ERROR_NO_MEM;
        libusb_unref_device(dev);
        if (r < 0)
            break;
    }
    free(list);
    return r < 0 ? r : LIBUSB_SUCCESS;
}

/* the configuration descriptor at idx (its whole length; NULL: none) */
static const unsigned char *rd_config(struct rd_device_priv *dp, int idx, int value, uint16_t *total)
{
    uint32_t off = LIBUSB_DT_DEVICE_SIZE;
    for (int i = 0; off + LIBUSB_DT_CONFIG_SIZE <= dp->desclen; i++) {
        const unsigned char *c = dp->desc + off;
        uint16_t t = (uint16_t)(c[2] | c[3] << 8);
        if (t < LIBUSB_DT_CONFIG_SIZE || off + t > dp->desclen)
            return NULL;
        if (i == idx || (idx < 0 && c[5] == value)) {
            *total = t;
            return c;
        }
        off += t;
    }
    return NULL;
}

static int rd_copy_config(const unsigned char *c, uint16_t total, void *buf, size_t len)
{
    if (!c)
        return LIBUSB_ERROR_NOT_FOUND;
    if (len > total)
        len = total;
    memcpy(buf, c, len);
    return (int)len;
}

static int rd_get_config_descriptor(struct libusb_device *dev, uint8_t idx, void *buf, size_t len)
{
    uint16_t t = 0;
    const unsigned char *c = rd_config(usbi_get_device_priv(dev), idx, 0, &t);
    return rd_copy_config(c, t, buf, len);
}

static int rd_get_active_config_descriptor(struct libusb_device *dev, void *buf, size_t len)
{
    struct rd_device_priv *dp = usbi_get_device_priv(dev);
    uint16_t t = 0;
    if (!dp->config)
        return LIBUSB_ERROR_NOT_FOUND;
    const unsigned char *c = rd_config(dp, -1, dp->config, &t);
    return rd_copy_config(c, t, buf, len);
}

static int rd_get_config_descriptor_by_value(struct libusb_device *dev, uint8_t value, void **buf)
{
    uint16_t t = 0;
    const unsigned char *c = rd_config(usbi_get_device_priv(dev), -1, value, &t);
    if (!c)
        return LIBUSB_ERROR_NOT_FOUND;
    *buf = (void *)c;
    return t;
}

static void rd_destroy_device(struct libusb_device *dev)
{
    struct rd_device_priv *dp = usbi_get_device_priv(dev);
    free(dp->desc);
    dp->desc = NULL;
}

static int rd_open(struct libusb_device_handle *handle)
{
    struct libusb_context *ctx = HANDLE_CTX(handle);
    struct rd_device_priv *dp = usbi_get_device_priv(handle->dev);
    struct rd_handle_priv *hp = usbi_get_device_handle_priv(handle);
    hp->req = hp->ev = -1;
    hp->ev_added = 0;
    list_init(&hp->inflight);
    usbi_mutex_init(&hp->req_lock);
    usbi_mutex_init(&hp->ev_lock);
    uint32_t h = 0;
    int r = LIBUSB_ERROR_NO_DEVICE;
    if ((hp->req = rd_connect(ctx)) < 0 || (r = rd_call(hp->req, RPUSB_OPEN, dp->id, 0, &h, NULL, NULL)) < 0)
        goto fail;
    r = LIBUSB_ERROR_NO_DEVICE;
    if ((hp->ev = rd_connect(ctx)) < 0 || (r = rd_call(hp->ev, RPUSB_EVENTS, h, 0, NULL, NULL, NULL)) < 0)
        goto fail;
    if ((r = usbi_add_event_source(ctx, hp->ev, POLLIN)) < 0)
        goto fail;
    hp->ev_added = 1;
    return LIBUSB_SUCCESS;
fail:
    if (hp->ev >= 0)
        close(hp->ev);
    if (hp->req >= 0)
        close(hp->req);
    hp->req = hp->ev = -1;
    usbi_mutex_destroy(&hp->req_lock);
    usbi_mutex_destroy(&hp->ev_lock);
    return r;
}

static void rd_close(struct libusb_device_handle *handle)
{
    struct rd_handle_priv *hp = usbi_get_device_handle_priv(handle);
    if (hp->ev_added)
        usbi_remove_event_source(HANDLE_CTX(handle), hp->ev);
    if (hp->req >= 0)
        close(hp->req);                 /* (rumpusb: the device let go, its transfers ended) */
    if (hp->ev >= 0)
        close(hp->ev);
    hp->req = hp->ev = -1;
    usbi_mutex_destroy(&hp->req_lock);
    usbi_mutex_destroy(&hp->ev_lock);
}

static int rd_get_configuration(struct libusb_device_handle *handle, uint8_t *config)
{
    uint32_t v = 0;
    int r = rd_hcall(handle, RPUSB_GET_CONFIG, 0, 0, &v);
    if (r == 0)
        *config = (uint8_t)v;
    return r;
}

static int rd_set_configuration(struct libusb_device_handle *handle, int config)
{
    int r = rd_hcall(handle, RPUSB_SET_CONFIG, (uint32_t)(config < 0 ? 0 : config), 0, NULL);
    if (r == 0)
        ((struct rd_device_priv *)usbi_get_device_priv(handle->dev))->config = (uint8_t)(config < 0 ? 0 : config);
    return r;
}

static int rd_claim_interface(struct libusb_device_handle *handle, uint8_t ifno)
{
    return rd_hcall(handle, RPUSB_CLAIM, ifno, 0, NULL);
}

static int rd_release_interface(struct libusb_device_handle *handle, uint8_t ifno)
{
    return rd_hcall(handle, RPUSB_RELEASE, ifno, 0, NULL);
}

static int rd_set_interface_altsetting(struct libusb_device_handle *handle, uint8_t ifno, uint8_t alt)
{
    return rd_hcall(handle, RPUSB_SET_ALT, ifno, alt, NULL);
}

static int rd_clear_halt(struct libusb_device_handle *handle, unsigned char ep)
{
    return rd_hcall(handle, RPUSB_CLEAR_HALT, ep, 0, NULL);
}

static int rd_reset_device(struct libusb_device_handle *handle)
{
    return rd_hcall(handle, RPUSB_RESET, 0, 0, NULL);
}

static int rd_submit_transfer(struct usbi_transfer *itransfer)
{
    struct libusb_transfer *t = USBI_TRANSFER_TO_LIBUSB_TRANSFER(itransfer);
    struct rd_handle_priv *hp = usbi_get_device_handle_priv(t->dev_handle);
    struct rd_transfer_priv *tp = usbi_get_transfer_priv(itransfer);
    struct rpusb_hdr h;
    uint32_t len = (uint32_t)t->length, niso = 0, isob = 0, setup = 0, in;
    memset(&h, 0, sizeof h);
    h.magic = RPUSB_MAGIC;
    h.op = RPUSB_SUBMIT;
    h.tag = (uint64_t)(uintptr_t)itransfer;
    switch (t->type) {
    case LIBUSB_TRANSFER_TYPE_CONTROL:
        if (t->length < (int)LIBUSB_CONTROL_SETUP_SIZE)
            return LIBUSB_ERROR_INVALID_PARAM;
        h.arg[0] = RPUSB_T_CONTROL;
        setup = LIBUSB_CONTROL_SETUP_SIZE;
        len -= setup;
        in = (t->buffer[0] & 0x80) != 0;
        break;
    case LIBUSB_TRANSFER_TYPE_ISOCHRONOUS:
        if (t->num_iso_packets <= 0 || t->num_iso_packets > RPUSB_MAX_ISO)
            return LIBUSB_ERROR_INVALID_PARAM;
        h.arg[0] = RPUSB_T_ISOC;
        niso = (uint32_t)t->num_iso_packets;
        isob = niso * 4;
        in = (t->endpoint & 0x80) != 0;
        break;
    case LIBUSB_TRANSFER_TYPE_BULK:
        h.arg[0] = RPUSB_T_BULK;
        in = (t->endpoint & 0x80) != 0;
        break;
    case LIBUSB_TRANSFER_TYPE_INTERRUPT:
        h.arg[0] = RPUSB_T_INTR;
        in = (t->endpoint & 0x80) != 0;
        break;
    default:
        return LIBUSB_ERROR_INVALID_PARAM;
    }
    h.arg[1] = t->endpoint;
    h.arg[2] = len;
    h.arg[3] = niso;
    h.arg[4] = ((t->flags & LIBUSB_TRANSFER_SHORT_NOT_OK) ? 1 : 0)
             | ((t->flags & LIBUSB_TRANSFER_ADD_ZERO_PACKET) ? 2 : 0);
    h.len = isob + setup + (in ? 0 : len);
    uint32_t *lens = NULL;
    if (niso) {
        if (!(lens = malloc(isob)))
            return LIBUSB_ERROR_NO_MEM;
        for (uint32_t j = 0; j < niso; j++)
            lens[j] = t->iso_packet_desc[j].length;
    }
    usbi_mutex_lock(&hp->ev_lock);
    list_add_tail(&tp->list, &hp->inflight);
    tp->queued = 1;
    int bad = hp->ev < 0 || rd_write(hp->ev, &h, sizeof h) < 0
        || (isob && rd_write(hp->ev, lens, isob) < 0)
        || ((setup || !in) && setup + (in ? 0 : len) && rd_write(hp->ev, t->buffer, setup + (in ? 0 : len)) < 0);
    if (bad) {
        list_del(&tp->list);
        tp->queued = 0;
    }
    usbi_mutex_unlock(&hp->ev_lock);
    free(lens);
    return bad ? LIBUSB_ERROR_NO_DEVICE : LIBUSB_SUCCESS;
}

static int rd_cancel_transfer(struct usbi_transfer *itransfer)
{
    struct libusb_transfer *t = USBI_TRANSFER_TO_LIBUSB_TRANSFER(itransfer);
    struct rd_handle_priv *hp = usbi_get_device_handle_priv(t->dev_handle);
    struct rpusb_hdr h;
    memset(&h, 0, sizeof h);
    h.magic = RPUSB_MAGIC;
    h.op = RPUSB_CANCEL;
    h.tag = (uint64_t)(uintptr_t)itransfer;     /* (as SUBMIT's: this one alone) */
    h.arg[0] = RPUSB_CANCEL_ONE;
    h.arg[1] = t->type == LIBUSB_TRANSFER_TYPE_CONTROL ? 0 : t->endpoint;
    usbi_mutex_lock(&hp->ev_lock);
    int bad = hp->ev < 0 || rd_write(hp->ev, &h, sizeof h) < 0;
    usbi_mutex_unlock(&hp->ev_lock);
    return bad ? LIBUSB_ERROR_NO_DEVICE : LIBUSB_SUCCESS;
}

static void rd_clear_transfer_priv(struct usbi_transfer *itransfer)
{
    struct libusb_transfer *t = USBI_TRANSFER_TO_LIBUSB_TRANSFER(itransfer);
    struct rd_handle_priv *hp = usbi_get_device_handle_priv(t->dev_handle);
    struct rd_transfer_priv *tp = usbi_get_transfer_priv(itransfer);
    usbi_mutex_lock(&hp->ev_lock);
    if (tp->queued) {
        list_del(&tp->list);
        tp->queued = 0;
    }
    usbi_mutex_unlock(&hp->ev_lock);
}

/* one completion read from the handle's events connection; < 0: it is gone */
static int rd_complete(struct libusb_device_handle *handle)
{
    struct rd_handle_priv *hp = usbi_get_device_handle_priv(handle);
    struct rpusb_hdr h;
    if (rd_read(hp->ev, &h, sizeof h) < 0 || h.magic != RPUSB_MAGIC || h.op != RPUSB_COMPLETE
        || h.len > RPUSB_MAX_PAYLOAD)
        return -1;
    unsigned char *p = NULL;
    if (h.len && (!(p = malloc(h.len)) || rd_read(hp->ev, p, h.len) < 0)) {
        free(p);
        return -1;
    }
    /* the transfer: one of this handle's, still in flight (else a late
       answer for one libusb has let go: dropped) */
    struct usbi_transfer *it = NULL;
    usbi_mutex_lock(&hp->ev_lock);
    struct rd_transfer_priv *tp;
    for_each_helper(tp, &hp->inflight, struct rd_transfer_priv) {
        struct usbi_transfer *cand = (struct usbi_transfer *)(uintptr_t)h.tag;
        if (usbi_get_transfer_priv(cand) == (void *)tp) {
            it = cand;
            list_del(&tp->list);
            tp->queued = 0;
            break;
        }
    }
    usbi_mutex_unlock(&hp->ev_lock);
    if (!it) {
        free(p);
        return 0;
    }
    struct libusb_transfer *t = USBI_TRANSFER_TO_LIBUSB_TRANSFER(it);
    uint32_t niso = h.arg[3], isob = niso * 8, setup = t->type == LIBUSB_TRANSFER_TYPE_CONTROL ? 8 : 0;
    if (isob > h.len || (t->type == LIBUSB_TRANSFER_TYPE_ISOCHRONOUS && niso != (uint32_t)t->num_iso_packets))
        niso = isob = 0;
    uint32_t dlen = h.len - isob, room = (uint32_t)t->length - setup;
    if (dlen > room)
        dlen = room;
    if (dlen)
        memcpy(t->buffer + setup, p + isob, dlen);
    usbi_mutex_lock(&it->lock);
    it->transferred = (int)h.arg[0];
    for (uint32_t j = 0; j < niso; j++) {
        uint32_t got, st;
        memcpy(&got, p + 8 * j, 4);
        memcpy(&st, p + 8 * j + 4, 4);
        t->iso_packet_desc[j].actual_length = got;
        t->iso_packet_desc[j].status = st == 0 ? LIBUSB_TRANSFER_COMPLETED : LIBUSB_TRANSFER_ERROR;
    }
    usbi_mutex_unlock(&it->lock);
    free(p);
    enum libusb_transfer_status s;
    switch (h.status) {
    case 0: s = LIBUSB_TRANSFER_COMPLETED; break;
    case RPUSB_E_CANCELLED: return usbi_handle_transfer_cancellation(it);
    case RPUSB_E_PIPE: s = LIBUSB_TRANSFER_STALL; break;
    case RPUSB_E_TIMEOUT: s = LIBUSB_TRANSFER_TIMED_OUT; break;
    case RPUSB_E_OVERFLOW: s = LIBUSB_TRANSFER_OVERFLOW; break;
    case RPUSB_E_NODEV: s = LIBUSB_TRANSFER_NO_DEVICE; break;
    default: s = LIBUSB_TRANSFER_ERROR;
    }
    return usbi_handle_transfer_completion(it, s);
}

static int rd_handle_events(struct libusb_context *ctx, void *event_data, unsigned int count,
                            unsigned int num_ready)
{
    struct pollfd *fds = event_data;
    for (unsigned int n = 0; n < count && num_ready > 0; n++) {
        if (!fds[n].revents)
            continue;
        num_ready--;
        struct libusb_device_handle *handle, *found = NULL;
        usbi_mutex_lock(&ctx->open_devs_lock);
        for_each_open_device(ctx, handle) {
            struct rd_handle_priv *hp = usbi_get_device_handle_priv(handle);
            if (hp->ev == fds[n].fd) {
                found = handle;
                break;
            }
        }
        usbi_mutex_unlock(&ctx->open_devs_lock);
        if (!found)
            continue;
        struct rd_handle_priv *hp = usbi_get_device_handle_priv(found);
        int gone = (fds[n].revents & (POLLERR | POLLHUP)) && !(fds[n].revents & POLLIN);
        if (!gone && rd_complete(found) < 0)
            gone = 1;
        if (gone) {                     /* rumpusb went, or the device: its transfers end */
            usbi_remove_event_source(ctx, hp->ev);
            hp->ev_added = 0;
            usbi_handle_disconnect(found);
        }
    }
    return LIBUSB_SUCCESS;
}

const struct usbi_os_backend usbi_backend = {
    .name = "Rainyday rumpusb",
    .caps = 0,
    .get_device_list = rd_get_device_list,
    .open = rd_open,
    .close = rd_close,
    .get_active_config_descriptor = rd_get_active_config_descriptor,
    .get_config_descriptor = rd_get_config_descriptor,
    .get_config_descriptor_by_value = rd_get_config_descriptor_by_value,
    .get_configuration = rd_get_configuration,
    .set_configuration = rd_set_configuration,
    .claim_interface = rd_claim_interface,
    .release_interface = rd_release_interface,
    .set_interface_altsetting = rd_set_interface_altsetting,
    .clear_halt = rd_clear_halt,
    .reset_device = rd_reset_device,
    .destroy_device = rd_destroy_device,
    .submit_transfer = rd_submit_transfer,
    .cancel_transfer = rd_cancel_transfer,
    .clear_transfer_priv = rd_clear_transfer_priv,
    .handle_events = rd_handle_events,
    .device_priv_size = sizeof(struct rd_device_priv),
    .device_handle_priv_size = sizeof(struct rd_handle_priv),
    .transfer_priv_size = sizeof(struct rd_transfer_priv),
};

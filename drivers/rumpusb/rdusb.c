/* rdusb: the NetBSD-kernel side of rumpusb (ticket 0080), built into the
   rump kernel's USB library (tools/rump-build.sh adds it to libusb). It
   takes every USB device no NetBSD driver in this kernel takes (as ugen
   would: a generic match) and says what it is: its configurations,
   interfaces, alternate settings and endpoints. Later it serves them to
   programs (libusb, route A).

   Serving them (route A): rumpusb.c's socket server calls in here (the
   rdusb_* below, under rump_schedule) for its clients, libusb's backend
   (drivers/libusb): the device list with descriptors, configuration,
   interfaces and alternate settings, and transfers of every kind, their
   completions handed back out through rumpcomp_rdusb_complete (rumpusb.c;
   the rumpcomp_ prefix keeps the host's name). drivers/lib/rpusb.h has the
   protocol.

   A first use: streaming from an MSi2500 SDR (1df7:2500, "black"), as
   Linux's drivers/media/usb/msi2500/msi2500.c starts it (its registers by
   vendor requests, alternate setting 1, isochronous IN from endpoint 0x81,
   3 x 1024 bytes a microframe at most), at 2.048 MS/s in its 8-bit format
   (504 I/Q samples in each 1024 bytes after a 16-byte header whose first
   word counts samples: a gap in it is samples lost). When the host program
   sets rdusb_stream_seconds before rump_init: so many seconds, each one
   reported (bytes, packets, samples lost, errors), then stopped. */
#include <sys/cdefs.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/kthread.h>
#include <sys/atomic.h>
#include <sys/kmem.h>
#include <sys/time.h>

#include <dev/usb/usb.h>
#include <dev/usb/usbdi.h>
#include <dev/usb/usbdi_util.h>
#include <dev/usb/usbdivar.h>

#include "../lib/rpusb.h"

#include <rump-sys/kern.h>
#include <rump/rumpuser.h>

/* (rdusb_lat) the host's monotonic clock, us: rump's own ticks at 100 Hz */
static uint64_t
rdusb_us(void)
{
	int64_t sec;
	long nsec;
	rumpuser_clock_gettime(RUMPUSER_CLOCK_ABSMONO, &sec, &nsec);
	return (uint64_t)sec * 1000000 + (uint64_t)nsec / 1000;
}

int rdusb_lat;                          /* (debug, RDUSB_LAT=N: submit-to-callback times, every N) */
static uint64_t rdusb_lat_sum, rdusb_lat_n, rdusb_lat_min = ~0ull, rdusb_lat_irq, rdusb_lat_sched, rdusb_lat_hand, rdusb_lat_uns, rdusb_lat_cb;
extern volatile uint64_t rumpcomp_irq_us, rumpcomp_irq_sched_us, rumpcomp_irq_done_us, rumpcomp_irq_unsched_us;   /* (rumphost.c: the last interrupt's arrival, its handler's start) */
int rdusb_stream_seconds;               /* set by the host program (rumpns_rdusb_stream_seconds) */

#define NXFER 8                         /* transfers in flight (Linux's msi2500: 8 URBs) */
#define NFRAME 8                        /* frames (microframes) in each (msi2500: 8 packets) */

#define RDUSB_MAXDEV 16
/* the most one NetBSD transfer moves on a bulk or interrupt pipe: its
   xhci takes one TRB per transfer (KASSERT len <= 0x10000; past it the
   whole rump kernel panics). A client's larger transfer (usbfs says
   there is no limit, so libusb sends 256 KiB ones: HackRF's) goes as
   pieces of this size in turn, ended by a short one, as Linux's xhci
   does with its TRBs */
#define RDX_PIECE 65536
#define RDUSB_NEP 32                    /* endpoints: (address & 15) | (IN ? 16 : 0) */

/* a transfer a client submitted (kept, with its usbd_xfer, for the next
   one on the same pipe: a transfer is not destroyed where it completes) */
struct rdx {
	struct rdx *next;
	struct rdusb_softc *sc;
	struct usbd_pipe *pipe;
	struct usbd_xfer *xfer;
	uint32_t bufsize, nframes;
	uint64_t tag;
	int type, in;
	uint32_t len;
	uint8_t *big;                       /* (len > RDX_PIECE: the whole data, sent or received in pieces) */
	uint8_t *bigbuf;                    /* big's room, kept with the transfer (no kmem_free in a
					       softint, where transfers end) */
	uint32_t bigsize;
	uint32_t off;                       /* (big: moved so far; the piece under way starts here) */
	uint64_t t0;                        /* (rdusb_lat) */
	uint32_t uflags_last;               /* (big: the last piece's flags: its zero-length packet) */
	uint16_t *frlen;                    /* (isochronous: asked, then moved) */
	uint16_t *asked;                    /* (isochronous: asked, kept for a resubmission) */
	uint16_t uflags;
	int requeue;                        /* rdx_abort: not the one cancelled: to be sent again */
	int aborting;                       /* rdx_abort: its callback not yet run */
	int again;                          /* rdx_abort: its callback said cancelled; it goes again */
	uint32_t *iso;                      /* (isochronous: the completion's pairs) */
	usb_device_request_t req;
};

struct rdusb_softc {
	device_t sc_dev;
	struct usbd_device *sc_udev;
	int sc_msi2500;
	int sc_id;                          /* in rdusb_devs; -1 none */
	char *sc_desc;                      /* the device descriptor, then every configuration's */
	int sc_desclen;
	int sc_open;
	volatile int sc_gone;
	struct usbd_pipe *sc_pipe_ep[RDUSB_NEP];
	struct usbd_interface *sc_pipe_if[RDUSB_NEP];
	kmutex_t sc_lock;                   /* sc_free */
	struct rdx *sc_free;
	/* streaming */
	struct usbd_interface *sc_iface;
	struct usbd_pipe *sc_pipe;
	struct usbd_xfer *sc_xfer[NXFER];
	uint16_t sc_frlen[NXFER][NFRAME];
	struct rdusb_ctx { struct rdusb_softc *sc; int i; } sc_ctx[NXFER];
	unsigned sc_fsize;                  /* bytes a frame at most */
	volatile int sc_running;
	volatile uint64_t sc_bytes, sc_packets, sc_lost, sc_errors, sc_xfers;
	uint32_t sc_next;                   /* the sample counter expected next */
	int sc_synced;
};

static int rdusb_match(device_t, cfdata_t, void *);
static void rdusb_attach(device_t, device_t, void *);
static int rdusb_detach(device_t, int);

CFDRIVER_DECL(rdusb, DV_DULL, NULL);
CFATTACH_DECL_NEW(rdusb, sizeof(struct rdusb_softc), rdusb_match, rdusb_attach, rdusb_detach, NULL);

static struct rdusb_softc *rdusb_devs[RDUSB_MAXDEV];
/* a reset (rdusb_reset) in progress: the device that comes back on that port takes the old id */
static struct usbd_port *rdusb_reset_port;
static volatile int rdusb_reset_id = -1, rdusb_reset_open, rdusb_reset_back;

/* the entry points rumpusb.c's server calls (as rumpns_rdusb_*) */
int rdusb_list(void *, size_t, size_t *);
int rdusb_open(uint32_t);
void rdusb_close(uint32_t);
int rdusb_set_config(uint32_t, int);
int rdusb_get_config(uint32_t, int *);
int rdusb_claim(uint32_t, int);
int rdusb_set_alt(uint32_t, int, int);
int rdusb_clear_halt(uint32_t, int);
int rdusb_reset(uint32_t);
int rdusb_submit(uint32_t, uint64_t, int, int, uint32_t, uint32_t, const uint32_t *,
    const void *, const void *, uint32_t);
int rdusb_cancel(uint32_t, int);
int rdusb_cancel_one(uint32_t, uint64_t, int);

/* rumpusb.c: a transfer done (tag, status, bytes; isochronous: n pairs of
   (bytes, status); the IN data) */
void rumpcomp_rdusb_complete(uint64_t tag, int status, uint32_t actual,
    const uint32_t *iso, uint32_t niso, const void *data, uint32_t datalen);
/* rumpusb.c: a device came or went (the kernel's usbfs is told) */
void rumpcomp_rdusb_devchange(void);

/* at any uhub port: the usbdevif locators (port, configuration, interface,
   vendor, product, release) all wildcards */
static int rdusb_locs[6] = { -1, -1, -1, -1, -1, -1 };
static const struct cfparent rdusb_pspec = { "usbdevif", NULL, DVUNIT_ANY };
static struct cfdata rdusb_cfdata[] = {
	{ .cf_name = "rdusb", .cf_atname = "rdusb", .cf_unit = 0, .cf_fstate = FSTATE_STAR,
	  .cf_loc = rdusb_locs, .cf_flags = 0, .cf_pspec = &rdusb_pspec },
	{ .cf_name = NULL }
};

static int
rdusb_match(device_t parent, cfdata_t match, void *aux)
{
	struct usb_attach_arg *uaa = aux;

	if (uaa->uaa_vendor == 0x1df7 && uaa->uaa_product == 0x2500)
		return UMATCH_VENDOR_PRODUCT;
	return UMATCH_GENERIC;              /* (what nothing else takes, as ugen) */
}

/* the configurations, interfaces, alternate settings and endpoints */
static void
rdusb_describe(struct rdusb_softc *sc)
{
	usb_device_descriptor_t *dd = usbd_get_device_descriptor(sc->sc_udev);
	aprint_normal_dev(sc->sc_dev, "%04x:%04x class %d/%d/%d, usb %x.%02x, %d configuration(s), max packet %d\n",
	    UGETW(dd->idVendor), UGETW(dd->idProduct), dd->bDeviceClass, dd->bDeviceSubClass,
	    dd->bDeviceProtocol, UGETW(dd->bcdUSB) >> 8, UGETW(dd->bcdUSB) & 0xff,
	    dd->bNumConfigurations, dd->bMaxPacketSize);
	usb_config_descriptor_t cd;
	if (usbd_get_config_desc(sc->sc_udev, 0, &cd) != 0)
		return;
	int len = UGETW(cd.wTotalLength);
	char *buf = kmem_alloc(len, KM_SLEEP);
	if (usbd_get_desc(sc->sc_udev, UDESC_CONFIG, 0, len, buf) != 0) {
		kmem_free(buf, len);
		return;
	}
	for (int off = 0; off + 2 <= len; ) {
		usb_descriptor_t *d = (usb_descriptor_t *)(buf + off);
		if (d->bLength < 2 || off + d->bLength > len)
			break;
		if (d->bDescriptorType == UDESC_CONFIG) {
			usb_config_descriptor_t *c = (void *)d;
			aprint_normal_dev(sc->sc_dev, " configuration %d: %d interface(s), %d mA\n",
			    c->bConfigurationValue, c->bNumInterface, c->bMaxPower * 2);
		} else if (d->bDescriptorType == UDESC_INTERFACE) {
			usb_interface_descriptor_t *id = (void *)d;
			aprint_normal_dev(sc->sc_dev, "  interface %d alt %d: class %d/%d/%d, %d endpoint(s)\n",
			    id->bInterfaceNumber, id->bAlternateSetting, id->bInterfaceClass,
			    id->bInterfaceSubClass, id->bInterfaceProtocol, id->bNumEndpoints);
		} else if (d->bDescriptorType == UDESC_ENDPOINT) {
			usb_endpoint_descriptor_t *ed = (void *)d;
			static const char *const type[] = { "control", "isochronous", "bulk", "interrupt" };
			int mps = UGETW(ed->wMaxPacketSize);
			aprint_normal_dev(sc->sc_dev, "   endpoint %02x %s %s, %d x %d bytes, interval %d\n",
			    ed->bEndpointAddress, UE_GET_DIR(ed->bEndpointAddress) == UE_DIR_IN ? "in" : "out",
			    type[UE_GET_XFERTYPE(ed->bmAttributes)], UE_GET_TRANS(mps) + 1, UE_GET_SIZE(mps),
			    ed->bInterval);
		}
		off += d->bLength;
	}
	kmem_free(buf, len);
}

/* the MSi2500's vendor request: a register write (cmd 0x41) or start (0x43)
   and stop (0x45), its 32-bit data as value (low) and index (high) */
static int
msi_cmd(struct rdusb_softc *sc, uint8_t cmd, uint32_t data)
{
	usb_device_request_t req;
	req.bmRequestType = UT_WRITE_VENDOR_DEVICE;
	req.bRequest = cmd;
	USETW(req.wValue, data & 0xffff);
	USETW(req.wIndex, data >> 16);
	USETW(req.wLength, 0);
	usbd_status err = usbd_do_request(sc->sc_udev, &req, NULL);
	if (err)
		aprint_error_dev(sc->sc_dev, "msi2500: request %#x %08x: %s\n", cmd, data, usbd_errstr(err));
	return err ? EIO : 0;
}

/* Linux's msi2500_set_usb_adc for f_sr in the 8-bit format (reg7 0x000c9407) */
static int
msi_adc(struct rdusb_softc *sc, uint32_t f_sr)
{
	const uint64_t f_ref = 24000000, pre_n = 2, lo_out = 12;
	uint32_t reg3 = 0x01000303, reg4 = 0x00000004, reg7 = 0x000c9407;
	uint64_t f_vco = 0;
	unsigned div_out;
	if (f_sr < 6000000)
		reg3 |= 0x1 << 20;
	else if (f_sr < 7000000)
		reg3 |= 0x5 << 20;
	else if (f_sr < 8500000)
		reg3 |= 0x9 << 20;
	else
		reg3 |= 0xd << 20;
	for (div_out = 4; div_out < 16; div_out += 2) {
		f_vco = (uint64_t)f_sr * div_out * lo_out;
		if (f_vco >= 202000000)
			break;
	}
	uint64_t div_n = f_vco / (pre_n * f_ref), k = f_vco % (pre_n * f_ref);
	uint64_t k_cw = k * 0x200000 / (pre_n * f_ref);
	reg3 |= (uint32_t)div_n << 16;
	reg3 |= (div_out / 2 - 1) << 10;
	reg3 |= ((k_cw >> 20) & 1) << 15;
	reg4 |= (uint32_t)(k_cw & 0x0fffff) << 8;
	static const uint32_t fixed[] = { 0x00608008, 0x00000c05, 0x00020000, 0x00480102, 0x00f38008 };
	for (unsigned i = 0; i < __arraycount(fixed); i++)
		if (msi_cmd(sc, 0x41, fixed[i]))
			return EIO;
	if (msi_cmd(sc, 0x41, reg7) || msi_cmd(sc, 0x41, reg4) || msi_cmd(sc, 0x41, reg3))
		return EIO;
	return 0;
}

static void rdusb_isoc_done(struct usbd_xfer *, void *, usbd_status);

static void
rdusb_isoc_start(struct rdusb_softc *sc, int i)
{
	for (int j = 0; j < NFRAME; j++)
		sc->sc_frlen[i][j] = sc->sc_fsize;
	usbd_setup_isoc_xfer(sc->sc_xfer[i], &sc->sc_ctx[i], sc->sc_frlen[i], NFRAME,
	    USBD_SHORT_XFER_OK, rdusb_isoc_done);
	usbd_status err = usbd_transfer(sc->sc_xfer[i]);
	if (err != USBD_IN_PROGRESS && err != USBD_NORMAL_COMPLETION)
		atomic_inc_64(&sc->sc_errors);
}

/* a transfer back: its frames looked at (each frame's data at its slot,
   fsize apart; 1024-byte transactions, each with its sample counter), and
   it goes again */
static void
rdusb_isoc_done(struct usbd_xfer *xfer, void *priv, usbd_status status)
{
	struct rdusb_ctx *c = priv;
	struct rdusb_softc *sc = c->sc;
	if (status == USBD_CANCELLED || !sc->sc_running)
		return;
	atomic_inc_64(&sc->sc_xfers);
	if (status != USBD_NORMAL_COMPLETION && status != USBD_SHORT_XFER)
		atomic_inc_64(&sc->sc_errors);
	else {
		uint8_t *buf = usbd_get_buffer(xfer);
		for (int j = 0; j < NFRAME; j++) {
			unsigned len = sc->sc_frlen[c->i][j];
			uint8_t *f = buf + (size_t)j * sc->sc_fsize;
			sc->sc_bytes += len;
			for (unsigned t = 0; t + 1024 <= len; t += 1024) {
				uint32_t n = f[t] | f[t + 1] << 8 | f[t + 2] << 16 | (uint32_t)f[t + 3] << 24;
				if (sc->sc_synced && n != sc->sc_next)
					sc->sc_lost += n - sc->sc_next;
				sc->sc_next = n + 504;
				sc->sc_synced = 1;
				sc->sc_packets++;
			}
		}
	}
	rdusb_isoc_start(sc, c->i);
}

/* the stream: set up, run for rdusb_stream_seconds, a line a second, stop */
static void
rdusb_stream(void *arg)
{
	struct rdusb_softc *sc = arg;
	device_t self = sc->sc_dev;
	usb_endpoint_descriptor_t *ed = NULL;
	int secs = rdusb_stream_seconds;

	if (usbd_device2interface_handle(sc->sc_udev, 0, &sc->sc_iface) ||
	    usbd_set_interface(sc->sc_iface, 1)) {
		aprint_error_dev(self, "msi2500: interface 0 alternate setting 1: not set\n");
		goto out;
	}
	usb_interface_descriptor_t *id = usbd_get_interface_descriptor(sc->sc_iface);
	for (int i = 0; id && i < id->bNumEndpoints; i++) {
		usb_endpoint_descriptor_t *e = usbd_interface2endpoint_descriptor(sc->sc_iface, i);
		if (e && UE_GET_XFERTYPE(e->bmAttributes) == UE_ISOCHRONOUS &&
		    UE_GET_DIR(e->bEndpointAddress) == UE_DIR_IN)
			ed = e;
	}
	if (!ed) {
		aprint_error_dev(self, "msi2500: no isochronous IN endpoint\n");
		goto out;
	}
	int mps = UGETW(ed->wMaxPacketSize);
	sc->sc_fsize = UE_GET_SIZE(mps) * (UE_GET_TRANS(mps) + 1);
	if (msi_adc(sc, 2048000))
		goto out;
	if (usbd_open_pipe(sc->sc_iface, ed->bEndpointAddress, USBD_EXCLUSIVE_USE, &sc->sc_pipe)) {
		aprint_error_dev(self, "msi2500: the pipe did not open\n");
		goto out;
	}
	for (int i = 0; i < NXFER; i++) {
		sc->sc_ctx[i].sc = sc;
		sc->sc_ctx[i].i = i;
		if (usbd_create_xfer(sc->sc_pipe, NFRAME * sc->sc_fsize, 0, NFRAME, &sc->sc_xfer[i])) {
			aprint_error_dev(self, "msi2500: no transfer %d\n", i);
			goto close;
		}
	}
	aprint_normal_dev(self, "msi2500: streaming from endpoint %02x, %u bytes a frame, %d x %d frames in flight, 2.048 MS/s\n",
	    ed->bEndpointAddress, sc->sc_fsize, NXFER, NFRAME);
	sc->sc_running = 1;
	for (int i = 0; i < NXFER; i++)
		rdusb_isoc_start(sc, i);
	if (msi_cmd(sc, 0x43, 0))
		goto stop;
	/* the rates by the clock, not by the sleeps: kpause's second is
	   ticks, which came out ~1% short (rates ~1% high; ticket 0082) */
	uint64_t b0 = 0, l0 = 0, total0 = 0, us0 = 0, ust0 = 0;
	struct timeval tv;
	microuptime(&tv);
	us0 = (uint64_t)tv.tv_sec * 1000000 + (uint64_t)tv.tv_usec;
	for (int s = 1; s <= secs; s++) {
		kpause("rdusb", false, hz, NULL);
		uint64_t b = sc->sc_bytes, l = sc->sc_lost;
		microuptime(&tv);
		uint64_t us = (uint64_t)tv.tv_sec * 1000000 + (uint64_t)tv.tv_usec;
		uint64_t dt = us > us0 ? us - us0 : 1;
		uint64_t rate = (b - b0) * 1000000 / dt;            /* bytes a second */
		aprint_normal_dev(self, "msi2500: second %d: %llu bytes in %llu us (%llu.%02llu MB/s), %llu packets, %llu samples lost, %llu errors, %llu transfers\n",
		    s, (unsigned long long)(b - b0), (unsigned long long)dt,
		    (unsigned long long)(rate / 1000000), (unsigned long long)(rate / 10000 % 100),
		    (unsigned long long)sc->sc_packets,
		    (unsigned long long)(l - l0), (unsigned long long)sc->sc_errors,
		    (unsigned long long)sc->sc_xfers);
		b0 = b;
		l0 = l;
		us0 = us;
		if (s == 1) {
			total0 = b;
			ust0 = us;
		}
	}
	if (secs > 1 && us0 > ust0) {
		uint64_t rate = (sc->sc_bytes - total0) * 1000000 / (us0 - ust0);
		aprint_normal_dev(self, "msi2500: seconds 2-%d: %llu.%02llu MB/s average, %llu samples lost in all\n", secs,
		    (unsigned long long)(rate / 1000000), (unsigned long long)(rate / 10000 % 100),
		    (unsigned long long)sc->sc_lost);
	}
	msi_cmd(sc, 0x45, 0);
	msi_cmd(sc, 0x41, 0x01000003);      /* (Linux: the tuner off) */
stop:
	sc->sc_running = 0;
	usbd_abort_pipe(sc->sc_pipe);
close:
	for (int i = 0; i < NXFER; i++)
		if (sc->sc_xfer[i])
			usbd_destroy_xfer(sc->sc_xfer[i]);
	usbd_close_pipe(sc->sc_pipe);
	aprint_normal_dev(self, "msi2500: stream done\n");
out:
	kthread_exit(0);
}

/* the device descriptor and every configuration descriptor, whole, for
   LIST (libusb reads its descriptors from here, not the device) */
static void
rdusb_cache_desc(struct rdusb_softc *sc)
{
	usb_device_descriptor_t *dd = usbd_get_device_descriptor(sc->sc_udev);
	int n = dd->bNumConfigurations, total = USB_DEVICE_DESCRIPTOR_SIZE;
	int lens[8];
	if (n > 8)
		n = 8;
	for (int i = 0; i < n; i++) {
		usb_config_descriptor_t cd;
		lens[i] = usbd_get_config_desc(sc->sc_udev, i, &cd) == 0 ? UGETW(cd.wTotalLength) : 0;
		total += lens[i];
	}
	sc->sc_desc = kmem_zalloc(total, KM_SLEEP);
	memcpy(sc->sc_desc, dd, USB_DEVICE_DESCRIPTOR_SIZE);
	int off = USB_DEVICE_DESCRIPTOR_SIZE;
	for (int i = 0; i < n; i++)
		if (lens[i] && usbd_get_desc(sc->sc_udev, UDESC_CONFIG, i, lens[i], sc->sc_desc + off) == 0)
			off += lens[i];
	sc->sc_desclen = off;
}

static void
rdusb_attach(device_t parent, device_t self, void *aux)
{
	struct rdusb_softc *sc = device_private(self);
	struct usb_attach_arg *uaa = aux;

	sc->sc_dev = self;
	sc->sc_udev = uaa->uaa_device;
	sc->sc_msi2500 = uaa->uaa_vendor == 0x1df7 && uaa->uaa_product == 0x2500;
	aprint_naive("\n");
	aprint_normal(": %s\n", sc->sc_msi2500 ? "MSi2500 SDR" : "a USB device, served by rumpusb");
	if (usbd_set_config_index(sc->sc_udev, 0, 1) != 0)
		aprint_error_dev(self, "its first configuration: not set\n");
	rdusb_describe(sc);
	rdusb_cache_desc(sc);
	mutex_init(&sc->sc_lock, MUTEX_DEFAULT, IPL_SOFTUSB);
	sc->sc_id = -1;
	if (rdusb_reset_id >= 0 && sc->sc_udev->ud_powersrc == rdusb_reset_port &&
	    !rdusb_devs[rdusb_reset_id]) {     /* (back from a reset: the same device to the kernel) */
		sc->sc_id = rdusb_reset_id;
		sc->sc_open = rdusb_reset_open;
		rdusb_devs[sc->sc_id] = sc;
		rdusb_reset_back = 1;
	}
	for (int i = 0; i < RDUSB_MAXDEV && sc->sc_id < 0; i++)
		if (!rdusb_devs[i]) {
			sc->sc_id = i;
			rdusb_devs[i] = sc;
			break;
		}
	rumpcomp_rdusb_devchange();
	if (sc->sc_msi2500 && rdusb_stream_seconds > 0 &&
	    kthread_create(PRI_NONE, 0, NULL, rdusb_stream, sc, NULL, "rdusbsdr") != 0)
		aprint_error_dev(self, "msi2500: no thread for the stream\n");
}

/* ---- serving clients (route A): called by rumpusb.c under rump_schedule ---- */

static int
rdusb_errno(usbd_status e)
{
	switch (e) {
	case USBD_NORMAL_COMPLETION: case USBD_SHORT_XFER: return 0;
	case USBD_CANCELLED: return RPUSB_E_CANCELLED;
	case USBD_STALLED: return RPUSB_E_PIPE;
	case USBD_TIMEOUT: return RPUSB_E_TIMEOUT;
	case USBD_NOMEM: return RPUSB_E_NOMEM;
	case USBD_INVAL: case USBD_BAD_ADDRESS: return RPUSB_E_INVAL;
	case USBD_IN_USE: return RPUSB_E_BUSY;
	default: return RPUSB_E_IO;
	}
}

static struct rdusb_softc *
rdusb_get(uint32_t id)
{
	struct rdusb_softc *sc = id < RDUSB_MAXDEV ? rdusb_devs[id] : NULL;
	return sc && !sc->sc_gone ? sc : NULL;
}

/* the device records (rpusb.h): *outlen the bytes they take (more than len:
   not all written) */
int
rdusb_list(void *buf, size_t len, size_t *outlen)
{
	size_t off = 0;
	for (int i = 0; i < RDUSB_MAXDEV; i++) {
		struct rdusb_softc *sc = rdusb_get(i);
		if (!sc || !sc->sc_desc)
			continue;
		struct rpusb_dev d;
		memset(&d, 0, sizeof d);
		d.id = i;
		d.bus = device_unit(sc->sc_udev->ud_bus->ub_usbctl);
		d.addr = sc->sc_udev->ud_addr;
		d.port = sc->sc_udev->ud_powersrc ? sc->sc_udev->ud_powersrc->up_portno : 0;
		d.speed = sc->sc_udev->ud_speed;        /* (NetBSD's 1-4: libusb's too) */
		d.desclen = sc->sc_desclen;
		usb_config_descriptor_t *cd = usbd_get_config_descriptor(sc->sc_udev);
		d.config = cd ? cd->bConfigurationValue : 0;
		const char *str[3] = { sc->sc_udev->ud_vendor, sc->sc_udev->ud_product, sc->sc_udev->ud_serial };
		size_t sl = 0;
		for (int k = 0; k < 3; k++) {
			size_t l = str[k] ? strlen(str[k]) : 0;
			d.strlen[k] = l > 126 ? 126 : (uint8_t)l;
			sl += d.strlen[k];
		}
		if (off + sizeof d + d.desclen + sl <= len) {
			char *o = (char *)buf + off;
			memcpy(o, &d, sizeof d);
			memcpy(o + sizeof d, sc->sc_desc, d.desclen);
			o += sizeof d + d.desclen;
			for (int k = 0; k < 3; k++) {
				memcpy(o, str[k], d.strlen[k]);
				o += d.strlen[k];
			}
		}
		off += sizeof d + d.desclen + sl;
	}
	*outlen = off;
	return 0;
}

static int
ep_index(int ep)
{
	return (ep & 15) | (UE_GET_DIR(ep) == UE_DIR_IN ? 16 : 0);
}

/* the transfers kept for pipe (all: NULL) destroyed (the host's context,
   never a completion's) */
static void
rdusb_free_kept(struct rdusb_softc *sc, struct usbd_pipe *pipe)
{
	struct rdx *keep = NULL, *gone = NULL;
	mutex_enter(&sc->sc_lock);
	while (sc->sc_free) {
		struct rdx *x = sc->sc_free;
		sc->sc_free = x->next;
		if (!pipe || x->pipe == pipe) {
			x->next = gone;
			gone = x;
		} else {
			x->next = keep;
			keep = x;
		}
	}
	sc->sc_free = keep;
	mutex_exit(&sc->sc_lock);
	while (gone) {
		struct rdx *x = gone;
		gone = x->next;
		usbd_destroy_xfer(x->xfer);
		if (x->frlen)
			kmem_free(x->frlen, x->nframes * sizeof(uint16_t));
		if (x->asked)
			kmem_free(x->asked, x->nframes * sizeof(uint16_t));
		if (x->iso)
			kmem_free(x->iso, x->nframes * 2 * sizeof(uint32_t));
		if (x->bigbuf)
			kmem_free(x->bigbuf, x->bigsize);
		kmem_free(x, sizeof *x);
	}
}

static void rdx_abort(struct rdusb_softc *, struct usbd_pipe *, int, uint64_t);

/* one endpoint's pipe (index i) aborted, its transfers ended (each one's
   end said, and back on sc_free: rdx_abort), closed */
static void
rdusb_close_pipe(struct rdusb_softc *sc, int i)
{
	struct usbd_pipe *p = sc->sc_pipe_ep[i];
	if (!p)
		return;
	rdx_abort(sc, p, 0, 0);
	rdusb_free_kept(sc, p);
	usbd_close_pipe(p);
	sc->sc_pipe_ep[i] = NULL;
	sc->sc_pipe_if[i] = NULL;
}

static void
rdusb_close_pipes(struct rdusb_softc *sc, struct usbd_interface *iface)
{
	for (int i = 0; i < RDUSB_NEP; i++)
		if (sc->sc_pipe_ep[i] && (!iface || sc->sc_pipe_if[i] == iface))
			rdusb_close_pipe(sc, i);
}

int
rdusb_open(uint32_t id)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	if (sc->sc_open)
		return RPUSB_E_BUSY;
	sc->sc_open = 1;
	return 0;
}

void
rdusb_close(uint32_t id)
{
	struct rdusb_softc *sc = id < RDUSB_MAXDEV ? rdusb_devs[id] : NULL;
	if (!sc)
		return;
	rdusb_close_pipes(sc, NULL);
	rdx_abort(sc, usbd_get_pipe0(sc->sc_udev), 0, 0);
	rdusb_free_kept(sc, NULL);
	sc->sc_open = 0;
}

int
rdusb_set_config(uint32_t id, int value)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	rdusb_close_pipes(sc, NULL);
	return rdusb_errno(usbd_set_config_no(sc->sc_udev, value, 1));
}

int
rdusb_get_config(uint32_t id, int *value)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	usb_config_descriptor_t *cd = usbd_get_config_descriptor(sc->sc_udev);
	*value = cd ? cd->bConfigurationValue : 0;
	return 0;
}

static struct usbd_interface *
rdusb_iface(struct rdusb_softc *sc, int ifno)
{
	struct usbd_interface *ifc;
	return usbd_device2interface_handle(sc->sc_udev, ifno, &ifc) == 0 ? ifc : NULL;
}

int
rdusb_claim(uint32_t id, int ifno)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	return rdusb_iface(sc, ifno) ? 0 : RPUSB_E_NOTFOUND;
}

int
rdusb_set_alt(uint32_t id, int ifno, int alt)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	struct usbd_interface *ifc = rdusb_iface(sc, ifno);
	if (!ifc)
		return RPUSB_E_NOTFOUND;
	rdusb_close_pipes(sc, ifc);
	return rdusb_errno(usbd_set_interface(ifc, alt));
}

/* the pipe for an endpoint: open, or opened now on the interface (in its
   current alternate setting) that has it */
static struct usbd_pipe *
rdusb_pipe(struct rdusb_softc *sc, int ep, int *err)
{
	int i = ep_index(ep);
	if (sc->sc_pipe_ep[i])
		return sc->sc_pipe_ep[i];
	usb_config_descriptor_t *cd = usbd_get_config_descriptor(sc->sc_udev);
	for (int n = 0; cd && n < cd->bNumInterface; n++) {
		struct usbd_interface *ifc = rdusb_iface(sc, n);
		usb_interface_descriptor_t *id = ifc ? usbd_get_interface_descriptor(ifc) : NULL;
		for (int e = 0; id && e < id->bNumEndpoints; e++) {
			usb_endpoint_descriptor_t *ed = usbd_interface2endpoint_descriptor(ifc, e);
			if (!ed || ed->bEndpointAddress != ep)
				continue;
			usbd_status st = usbd_open_pipe(ifc, ep, USBD_EXCLUSIVE_USE, &sc->sc_pipe_ep[i]);
			if (st) {
				*err = rdusb_errno(st);
				return NULL;
			}
			sc->sc_pipe_if[i] = ifc;
			return sc->sc_pipe_ep[i];
		}
	}
	*err = RPUSB_E_NOTFOUND;
	return NULL;
}

/* a port reset, as Linux's usb_reset_device: the device forgets what it was
   doing (an MSi2500 stopped once streams nothing until then). On xHCI an
   addressed device cannot simply be reset in place, so it is enumerated
   anew, as after a firmware upload: usb_needs_reattach, and the bus's event
   thread (the only one that may) detaches it, resets its port and attaches
   it again. rdusb's attach gives it its old id; rumpusb waits here, so it
   lists the devices only after, and the kernel's usbfs sees the same device
   throughout. Its transfers end (cancelled); the configuration is the first
   again, every interface at alternate 0. */
int
rdusb_reset(uint32_t id)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	struct usbd_device *ud = sc->sc_udev;
	struct usbd_port *up = ud->ud_powersrc;
	if (!up || !up->up_parent || rdusb_reset_id >= 0)
		return up && up->up_parent ? RPUSB_E_BUSY : RPUSB_E_IO;
	int port = up->up_portno;
	rdusb_reset_port = up;
	rdusb_reset_open = sc->sc_open;
	rdusb_reset_back = 0;
	rdusb_reset_id = (int)id;
	usb_needs_reattach(ud);             /* (sc is gone once the event thread has been) */
	for (int ms = 0; !rdusb_reset_back && ms < 10000; ms += 20)
		kpause("rdusbrst", false, mstohz(20) ? mstohz(20) : 1, NULL);
	int r = rdusb_reset_back ? 0 : RPUSB_E_NODEV;
	rdusb_reset_id = -1;
	rdusb_reset_port = NULL;
	if (r)
		printf("rdusb: reset of device %u on port %d: not back\n", id, port);
	return r;
}

int
rdusb_clear_halt(uint32_t id, int ep)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	int err = 0;
	struct usbd_pipe *p = rdusb_pipe(sc, ep, &err);
	if (!p)
		return err;
	usbd_clear_endpoint_stall(p);
	return 0;
}

static void rdx_setup(struct rdx *);

/* the piece of a big transfer under way */
static uint32_t
rdx_piece(struct rdx *x)
{
	uint32_t left = x->len - x->off;
	return left < RDX_PIECE ? left : RDX_PIECE;
}

static void
rdx_unbig(struct rdx *x)
{
	x->big = NULL;                      /* (its room stays: rdusb_free_kept frees it) */
}

static void
rdusb_xfer_done(struct usbd_xfer *xfer, void *priv, usbd_status status)
{
	struct rdx *x = priv;
	struct rdusb_softc *sc = x->sc;
	if (rdusb_lat) {
		uint64_t now = rdusb_us(), us = now - x->t0;
		if (rumpcomp_irq_us > x->t0) {
			rdusb_lat_irq += rumpcomp_irq_us - x->t0;
			rdusb_lat_sched += rumpcomp_irq_sched_us - rumpcomp_irq_us;
			if (rumpcomp_irq_done_us > rumpcomp_irq_sched_us)
				rdusb_lat_hand += rumpcomp_irq_done_us - rumpcomp_irq_sched_us;
			if (rumpcomp_irq_unsched_us > rumpcomp_irq_done_us) {
				rdusb_lat_uns += rumpcomp_irq_unsched_us - rumpcomp_irq_done_us;
				rdusb_lat_cb += now - rumpcomp_irq_unsched_us;
			}
		}
		rdusb_lat_sum += us;
		if (us < rdusb_lat_min)
			rdusb_lat_min = us;
		if (++rdusb_lat_n == (uint64_t)rdusb_lat) {
			printf("rdusb: %llu transfers, submit to callback %llu us each, least %llu; "
			    "submit to interrupt %llu, interrupt to its handler %llu, the handler %llu, "
			    "its unschedule %llu, then to the callback %llu\n",
			    (unsigned long long)rdusb_lat_n, (unsigned long long)(rdusb_lat_sum / rdusb_lat_n),
			    (unsigned long long)rdusb_lat_min, (unsigned long long)(rdusb_lat_irq / rdusb_lat_n),
			    (unsigned long long)(rdusb_lat_sched / rdusb_lat_n),
			    (unsigned long long)(rdusb_lat_hand / rdusb_lat_n), (unsigned long long)(rdusb_lat_uns / rdusb_lat_n),
			    (unsigned long long)(rdusb_lat_cb / rdusb_lat_n));
			rdusb_lat_sum = rdusb_lat_n = rdusb_lat_irq = rdusb_lat_sched = 0;
			rdusb_lat_hand = rdusb_lat_uns = rdusb_lat_cb = 0;
			rdusb_lat_min = ~0ull;
		}
	}
	if (x->aborting) {
		x->aborting = 0;
		if (x->requeue && status == USBD_CANCELLED) {
			x->again = 1;               /* (rdx_abort sends it again, in its turn) */
			return;
		}
	}
	uint32_t actual = 0;
	void *buf = NULL;
	usbd_get_xfer_status(xfer, NULL, &buf, &actual, NULL);
	int st = rdusb_errno(status);
	if (x->type == RPUSB_T_ISOC) {
		/* each packet's data stays where its slot began (the lengths
		   asked for, in turn): libusb's layout too, so the buffer goes
		   whole */
		uint32_t *iso = x->iso;
		uint32_t n = x->nframes, total = 0;
		for (uint32_t j = 0; j < n; j++) {
			uint32_t got = st == 0 ? x->frlen[j] : 0;
			iso[2 * j] = got;
			iso[2 * j + 1] = st;
			total += got;
		}
		rumpcomp_rdusb_complete(x->tag, st, total, iso, n,
		    x->in && st == 0 ? usbd_get_buffer(xfer) : NULL, x->in && st == 0 ? x->len : 0);
	} else if (x->big) {
		if (st == 0 && x->in && actual)
			memcpy(x->big + x->off, usbd_get_buffer(xfer), actual);
		uint32_t piece = rdx_piece(x);
		if (st == 0)
			x->off += actual;
		if (st == 0 && actual == piece && x->off < x->len) {
			rdx_setup(x);               /* (the next piece) */
			usbd_status ts = usbd_transfer(x->xfer);
			if (ts == USBD_IN_PROGRESS || ts == USBD_NORMAL_COMPLETION)
				return;
			st = rdusb_errno(ts);
		}
		rumpcomp_rdusb_complete(x->tag, st, x->off, NULL, 0, x->in && x->off ? x->big : NULL,
		    x->in ? x->off : 0);
		rdx_unbig(x);
	} else {
		const uint8_t *data = NULL;
		uint32_t dlen = 0;
		if (x->in && st == 0) {
			data = usbd_get_buffer(xfer);
			dlen = actual;
		}
		rumpcomp_rdusb_complete(x->tag, st, actual, NULL, 0, data, dlen);
	}
	mutex_enter(&sc->sc_lock);
	x->next = sc->sc_free;
	sc->sc_free = x;
	mutex_exit(&sc->sc_lock);
}

/* a kept transfer for this pipe that fits (its buffer, its frames), or a
   new one */
static struct rdx *
rdusb_rdx(struct rdusb_softc *sc, struct usbd_pipe *pipe, uint32_t len, uint32_t nframes, int *err)
{
	uint32_t want = len ? len : 1;
	if (!nframes && pipe != usbd_get_pipe0(sc->sc_udev) && want > RDX_PIECE)
		want = RDX_PIECE;               /* (a big one goes in pieces) */
	mutex_enter(&sc->sc_lock);
	for (struct rdx **pp = &sc->sc_free; *pp; pp = &(*pp)->next) {
		struct rdx *x = *pp;
		if (x->pipe == pipe && x->nframes == nframes && x->bufsize >= want) {
			*pp = x->next;
			mutex_exit(&sc->sc_lock);
			return x;
		}
	}
	mutex_exit(&sc->sc_lock);
	struct rdx *x = kmem_zalloc(sizeof *x, KM_SLEEP);
	x->sc = sc;
	x->pipe = pipe;
	x->bufsize = want;
	x->nframes = nframes;
	if (usbd_create_xfer(pipe, want, 0, nframes, &x->xfer)) {
		kmem_free(x, sizeof *x);
		*err = RPUSB_E_NOMEM;
		return NULL;
	}
	if (nframes) {
		x->frlen = kmem_zalloc(nframes * sizeof(uint16_t), KM_SLEEP);
		x->asked = kmem_zalloc(nframes * sizeof(uint16_t), KM_SLEEP);
		x->iso = kmem_zalloc(nframes * 2 * sizeof(uint32_t), KM_SLEEP);
	}
	return x;
}

/* x set up to go (again: its OUT data and setup packet are still in place) */
static void
rdx_setup(struct rdx *x)
{
	struct rdusb_softc *sc = x->sc;
	uint8_t *buf = usbd_get_buffer(x->xfer);
	if (x->type == RPUSB_T_CONTROL) {
		usbd_setup_default_xfer(x->xfer, sc->sc_udev, x, USBD_DEFAULT_TIMEOUT, &x->req,
		    x->len ? buf : NULL, x->len, x->uflags, rdusb_xfer_done);
	} else if (x->type == RPUSB_T_ISOC) {
		for (uint32_t j = 0; j < x->nframes; j++)
			x->frlen[j] = x->asked[j];
		usbd_setup_isoc_xfer(x->xfer, x, x->frlen, x->nframes, x->uflags | USBD_SHORT_XFER_OK, rdusb_xfer_done);
	} else if (x->big) {
		uint32_t piece = rdx_piece(x);
		if (!x->in)
			memcpy(buf, x->big + x->off, piece);
		usbd_setup_xfer(x->xfer, x, buf, piece, x->off + piece == x->len ? x->uflags_last : x->uflags,
		    USBD_NO_TIMEOUT, rdusb_xfer_done);
	} else
		usbd_setup_xfer(x->xfer, x, buf, x->len, x->uflags, USBD_NO_TIMEOUT, rdusb_xfer_done);
}

/* a transfer: type, endpoint, length; isochronous: niso packets of the
   lengths given; control: the setup packet; OUT: its data. Its completion
   comes through rumpcomp_rdusb_complete with the tag. */
int
rdusb_submit(uint32_t id, uint64_t tag, int type, int ep, uint32_t len, uint32_t niso,
    const uint32_t *isolens, const void *setup, const void *out, uint32_t flags)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	int err = 0;
	struct usbd_pipe *pipe;
	if (type == RPUSB_T_CONTROL)
		pipe = usbd_get_pipe0(sc->sc_udev);
	else if (!(pipe = rdusb_pipe(sc, ep, &err)))
		return err;
	if (type == RPUSB_T_ISOC && (niso == 0 || niso > RPUSB_MAX_ISO))
		return RPUSB_E_INVAL;
	if (len == 0 && (type == RPUSB_T_BULK || type == RPUSB_T_INTR) && UE_GET_DIR(ep) == UE_DIR_IN) {
		/* asked for nothing: done with nothing (Linux's usbfs lets it be
		   sent; NetBSD's controllers assert on an IN of length 0) */
		rumpcomp_rdusb_complete(tag, 0, 0, NULL, 0, NULL, 0);
		return 0;
	}
	struct rdx *x = rdusb_rdx(sc, pipe, len, type == RPUSB_T_ISOC ? niso : 0, &err);
	if (!x)
		return err;
	x->tag = tag;
	x->type = type;
	x->len = len;
	x->big = NULL;
	x->off = 0;
	if ((type == RPUSB_T_BULK || type == RPUSB_T_INTR) && len > RDX_PIECE) {
		if (x->bigsize < len) {
			if (x->bigbuf)
				kmem_free(x->bigbuf, x->bigsize);
			x->bigbuf = kmem_alloc(len, KM_SLEEP);
			x->bigsize = len;
		}
		x->big = x->bigbuf;
	}
	uint8_t *buf = usbd_get_buffer(x->xfer);
	uint16_t uflags = 0;
	if (type == RPUSB_T_CONTROL) {
		memcpy(&x->req, setup, sizeof x->req);
		x->in = (x->req.bmRequestType & UT_READ) != 0;
		if (!x->in && len)
			memcpy(buf, out, len);
		x->uflags = x->in ? USBD_SHORT_XFER_OK : 0;
	} else {
		x->in = UE_GET_DIR(ep) == UE_DIR_IN;
		if (!x->in && len)
			memcpy(x->big ? x->big : buf, out, len);
		if (x->in && !(flags & 1))      /* (rpusb flag 1: a short transfer is an error) */
			uflags |= USBD_SHORT_XFER_OK;
		if (!x->in && ((flags & 2) || len == 0))   /* (flag 2: end with a zero-length packet;
						   a zero-length OUT is one: NetBSD's controllers
						   assert on a length 0 without the flag) */
			uflags |= USBD_FORCE_SHORT_XFER;
		if (type == RPUSB_T_ISOC)
			for (uint32_t j = 0; j < niso; j++)
				x->asked[j] = isolens[j];
		x->uflags = uflags;
		if (x->big) {                   /* (the zero-length packet ends the last piece only) */
			x->uflags_last = uflags;
			x->uflags = uflags & ~USBD_FORCE_SHORT_XFER;
		}
	}
	rdx_setup(x);
	if (rdusb_lat)
		x->t0 = rdusb_us();
	usbd_status st = usbd_transfer(x->xfer);
	if (st != USBD_IN_PROGRESS && st != USBD_NORMAL_COMPLETION) {
		/* refused at once (an aborting pipe, the controller's no): no
		   callback runs for it (usbd_transfer), so its end is said here */
		rumpcomp_rdusb_complete(tag, rdusb_errno(st), 0, NULL, 0, NULL, 0);
		rdx_unbig(x);
		mutex_enter(&sc->sc_lock);
		x->next = sc->sc_free;
		sc->sc_free = x;
		mutex_exit(&sc->sc_lock);
	}
	return 0;
}

/* x ended here, with status (it never reached its callback) */
static void
rdx_end(struct rdx *x, int status)
{
	struct rdusb_softc *sc = x->sc;
	uint32_t moved = x->big ? x->off : 0;      /* (a big one's pieces before: theirs) */
	rumpcomp_rdusb_complete(x->tag, status, moved, NULL, 0, x->in && moved ? x->big : NULL, x->in ? moved : 0);
	rdx_unbig(x);
	mutex_enter(&sc->sc_lock);
	x->next = sc->sc_free;
	sc->sc_free = x;
	mutex_exit(&sc->sc_lock);
}

/* The pipe aborted: what of ours is on it ends cancelled, except, with
   one (keep_all_but), the others, which are sent again in their order,
   unseen by their clients.
   NetBSD's abort (usbd_ar_pipe) calls back only for transfers the
   controller had begun; one still queued behind them (NOT_STARTED: a
   serialised pipe, as xHCI's interrupt pipes, starts one at a time) is
   taken off the queue without a word, so its client would wait for it
   forever. So ours are listed first, and those the abort passed over in
   silence are ended (or sent again) here.
   NetBSD cannot abort one transfer alone either (xhci_abortx empties the
   endpoint's whole ring; usbd_xfer_abort is the pipe methods' own), hence
   the resending. What a resent IN transfer had received before the abort
   is lost, as in any abort: only the oldest can have begun. A pipe with a
   transfer not ours on it (NetBSD's own control requests) is aborted
   whole, the one asked for included. */
static void
rdx_abort(struct rdusb_softc *sc, struct usbd_pipe *pipe, int one, uint64_t tag)
{
	kmutex_t *bl = pipe->up_dev->ud_bus->ub_lock;
	struct usbd_xfer *xfer;
	int n = 0, foreign = 0, found = 0;
	mutex_enter(bl);
	SIMPLEQ_FOREACH(xfer, &pipe->up_queue, ux_next) {
		struct rdx *x = xfer->ux_priv;
		if (xfer->ux_callback != rdusb_xfer_done || !x || x->sc != sc)
			foreign = 1;
		else {
			n++;
			found |= x->tag == tag;
		}
	}
	mutex_exit(bl);
	if (one && !found)
		return;                         /* (ended already: its completion is on its way) */
	struct rdx **list = n ? kmem_alloc(n * sizeof *list, KM_SLEEP) : NULL;
	int k = 0;
	mutex_enter(bl);
	SIMPLEQ_FOREACH(xfer, &pipe->up_queue, ux_next) {
		struct rdx *x = xfer->ux_priv;
		if (xfer->ux_callback != rdusb_xfer_done || !x || x->sc != sc || k == n)
			continue;
		x->aborting = 1;
		x->again = 0;
		x->requeue = one && !foreign && x->tag != tag;
		list[k++] = x;
	}
	mutex_exit(bl);
	if (pipe == usbd_get_pipe0(sc->sc_udev))
		usbd_abort_default_pipe(sc->sc_udev);
	else
		usbd_abort_pipe(pipe);
	for (int i = 0; i < k; i++) {
		struct rdx *x = list[i];
		if (x->again || (x->aborting && x->requeue)) {
			x->aborting = x->again = x->requeue = 0;
			rdx_setup(x);
			usbd_status st = usbd_transfer(x->xfer);
			if (st != USBD_IN_PROGRESS && st != USBD_NORMAL_COMPLETION)
				rdx_end(x, rdusb_errno(st));
		} else if (x->aborting) {       /* (passed over in silence) */
			x->aborting = x->requeue = 0;
			rdx_end(x, RPUSB_E_CANCELLED);
		}
	}
	if (list)
		kmem_free(list, n * sizeof *list);
}

static struct usbd_pipe *
rdusb_ep_pipe(struct rdusb_softc *sc, int ep)
{
	return (ep & 15) == 0 ? usbd_get_pipe0(sc->sc_udev) : sc->sc_pipe_ep[ep_index(ep)];
}

/* what is queued on an endpoint ends (its completions: cancelled) */
int
rdusb_cancel(uint32_t id, int ep)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	struct usbd_pipe *pipe = rdusb_ep_pipe(sc, ep);
	if (pipe)
		rdx_abort(sc, pipe, 0, 0);
	return 0;
}

/* one transfer cancelled (the client's tag), the rest on its endpoint
   going on, as Linux's usbfs and libusb cancel one (rdx_abort) */
int
rdusb_cancel_one(uint32_t id, uint64_t tag, int ep)
{
	struct rdusb_softc *sc = rdusb_get(id);
	if (!sc)
		return RPUSB_E_NODEV;
	struct usbd_pipe *pipe = rdusb_ep_pipe(sc, ep);
	if (pipe)
		rdx_abort(sc, pipe, 1, tag);
	return 0;
}

static int
rdusb_detach(device_t self, int flags)
{
	struct rdusb_softc *sc = device_private(self);
	sc->sc_gone = 1;
	if (sc->sc_id >= 0)
		rdusb_devs[sc->sc_id] = NULL;
	rdusb_close_pipes(sc, NULL);
	rdusb_free_kept(sc, NULL);
	if (sc->sc_desc)
		kmem_free(sc->sc_desc, sc->sc_desclen);
	rumpcomp_rdusb_devchange();
	return 0;
}

RUMP_COMPONENT(RUMP_COMPONENT_DEV)
{
	int error;

	if ((error = config_cfdriver_attach(&rdusb_cd)) != 0 ||
	    (error = config_cfattach_attach("rdusb", &rdusb_ca)) != 0 ||
	    (error = config_cfdata_attach(rdusb_cfdata, 1)) != 0)
		printf("rdusb: not registered: %d\n", error);
}

/* Devices left on a root hub's ports by an earlier rumpusb (a restart: the
   controller reset, the ports still powered and connected) show no
   change, and NetBSD's hub driver looks only at ports whose change bits
   say something happened: they would never be found. As Linux's hub
   activation, every root port that is connected but has no device is
   marked for a reattach (NetBSD's own up_reattach, as usb_needs_reattach
   does) and its bus explored again. After rump_init (the first explore
   done); returns how many ports were marked. */
int
rdusb_rescan_roots(void)
{
	int marked = 0;
	deviter_t di;
	for (device_t dv = deviter_first(&di, DEVITER_F_ROOT_FIRST); dv; dv = deviter_next(&di)) {
		if (!device_is_a(dv, "usb"))
			continue;
		/* usb.c's softc begins with its bus (struct usb_softc: sc_bus first) */
		struct usbd_bus *bus = *(struct usbd_bus **)device_private(dv);
		struct usbd_device *root = bus ? bus->ub_roothub : NULL;
		if (!root || !root->ud_hub)
			continue;
		int n = root->ud_hub->uh_hubdesc.bNbrPorts, mark = 0;
		for (int port = 1; port <= n; port++) {
			struct usbd_port *up = &root->ud_hub->uh_ports[port - 1];
			usb_port_status_t ps;
			if (up->up_dev || usbd_get_port_status(root, port, &ps))
				continue;
			if (!(UGETW(ps.wPortStatus) & UPS_CURRENT_CONNECT_STATUS))
				continue;
			mutex_enter(bus->ub_lock);
			up->up_reattach = 1;
			mutex_exit(bus->ub_lock);
			printf("%s: port %d: connected, not found: looked at again\n", device_xname(dv), port);
			mark++;
		}
		if (mark) {
			mutex_enter(bus->ub_lock);
			bus->ub_needsexplore = 1;
			cv_signal(&bus->ub_needsexplore_cv);
			mutex_exit(bus->ub_lock);
		}
		marked += mark;
	}
	deviter_release(&di);
	return marked;
}

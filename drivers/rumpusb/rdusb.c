/* rdusb: the NetBSD-kernel side of rumpusb (ticket 0080), built into the
   rump kernel's USB library (tools/rump-build.sh adds it to libusb). It
   takes every USB device no NetBSD driver in this kernel takes (as ugen
   would: a generic match) and says what it is: its configurations,
   interfaces, alternate settings and endpoints. Later it serves them to
   programs (libusb, route A).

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

#include <dev/usb/usb.h>
#include <dev/usb/usbdi.h>
#include <dev/usb/usbdi_util.h>

#include <rump-sys/kern.h>

int rdusb_stream_seconds;               /* set by the host program (rumpns_rdusb_stream_seconds) */

#define NXFER 8                         /* transfers in flight (Linux's msi2500: 8 URBs) */
#define NFRAME 8                        /* frames (microframes) in each (msi2500: 8 packets) */

struct rdusb_softc {
	device_t sc_dev;
	struct usbd_device *sc_udev;
	int sc_msi2500;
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

CFDRIVER_DECL(rdusb, DV_DULL, NULL);
CFATTACH_DECL_NEW(rdusb, sizeof(struct rdusb_softc), rdusb_match, rdusb_attach, NULL, NULL);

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
	uint64_t b0 = 0, l0 = 0, total0 = 0;
	for (int s = 1; s <= secs; s++) {
		kpause("rdusb", false, hz, NULL);
		uint64_t b = sc->sc_bytes, l = sc->sc_lost;
		aprint_normal_dev(self, "msi2500: second %d: %llu bytes (%llu.%02llu MB/s), %llu packets, %llu samples lost, %llu errors, %llu transfers\n",
		    s, (unsigned long long)(b - b0), (unsigned long long)((b - b0) / 1000000),
		    (unsigned long long)((b - b0) / 10000 % 100), (unsigned long long)sc->sc_packets,
		    (unsigned long long)(l - l0), (unsigned long long)sc->sc_errors,
		    (unsigned long long)sc->sc_xfers);
		b0 = b;
		l0 = l;
		if (s == 1)
			total0 = b;
	}
	if (secs > 1)
		aprint_normal_dev(self, "msi2500: seconds 2-%d: %llu.%02llu MB/s average, %llu samples lost in all\n", secs,
		    (unsigned long long)((sc->sc_bytes - total0) / (secs - 1) / 1000000),
		    (unsigned long long)((sc->sc_bytes - total0) / (secs - 1) / 10000 % 100),
		    (unsigned long long)sc->sc_lost);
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
	if (sc->sc_msi2500 && rdusb_stream_seconds > 0 &&
	    kthread_create(PRI_NONE, 0, NULL, rdusb_stream, sc, NULL, "rdusbsdr") != 0)
		aprint_error_dev(self, "msi2500: no thread for the stream\n");
}

RUMP_COMPONENT(RUMP_COMPONENT_DEV)
{
	int error;

	if ((error = config_cfdriver_attach(&rdusb_cd)) != 0 ||
	    (error = config_cfattach_attach("rdusb", &rdusb_ca)) != 0 ||
	    (error = config_cfdata_attach(rdusb_cfdata, 1)) != 0)
		printf("rdusb: not registered: %d\n", error);
}

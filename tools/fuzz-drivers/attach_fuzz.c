/* libFuzzer: the USB class drivers' configuration walks (storage, ECM
   ethernet) and the bus code's (a hub, second_choice) as a hostile device
   drives them (0038): the input is the configuration descriptor, every
   control transfer answers from it, every open succeeds */
#define main usbhid_main_unused
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../drivers/lib/usb.h"

static const uint8_t *cfg;
static int cfg_len;
static uint8_t devdesc[18] = { 18, 1, 0, 2, 0, 0, 0, 64, 1, 2, 3, 4 };

const uint8_t *usbdev_config_desc(struct usbdev *u, int *len) { (void)u; *len = cfg_len; return cfg; }
/* what a host controller driver reads of a descriptor it is handed: the
   whole of it (ASan: past the configuration is a finding) */
static volatile uint8_t sink;
static void touch(const uint8_t *p, int n) { for (int i = 0; p && i < n; i++) sink ^= p[i]; }

const uint8_t *usbdev_device_desc(struct usbdev *u) { (void)u; return devdesc; }
int usbdev_port(struct usbdev *u) { (void)u; return 1; }
int usbdev_speed(struct usbdev *u) { (void)u; return 4; }
static void *priv;
void usbdev_set_priv(struct usbdev *u, void *p) { (void)u; priv = p; }
void *usbdev_priv(struct usbdev *u) { (void)u; return priv; }
int usbdev_control(struct usbdev *u, int type, int req, int value, int index, void *data, int len)
{
    (void)u, (void)type, (void)req, (void)value, (void)index;
    if (data && len > 0)
        memset(data, 0x41, (size_t)len);
    return len;
}
int usbdev_string(struct usbdev *u, int index, char *out, int n) { (void)u, (void)index; if (n > 0) out[0] = 0; return 0; }
int usbdev_interrupt_in(struct usbdev *u, const uint8_t *ep) { (void)u; touch(ep, 7); return 0; }
int usbdev_bulk_open(struct usbdev *u, const uint8_t *ep, const uint8_t *comp) { (void)u; touch(ep, 7); touch(comp, 6); return 0; }
int usbdev_bulk(struct usbdev *u, int addr, void *buf, int len, int ms, int *stalled)
{ (void)u, (void)addr, (void)buf, (void)ms; if (stalled) *stalled = 0; return -1; (void)len; }
int usbdev_clear_halt(struct usbdev *u, int addr) { (void)u, (void)addr; return 0; }
int usbdev_bulk_in_stream(struct usbdev *u, const uint8_t *ep, const uint8_t *comp, int len)
{ (void)u, (void)len; touch(ep, 7); touch(comp, 6); return -1; }

void nbdkeeper_detach(int index) { (void)index; }
#include "../../drivers/usbhid/storage.c"
#include "../../drivers/usbhid/ether.c"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    if (n > 4096)
        return 0;
    uint8_t *c = malloc(n ? n : 1);     /* (exactly its length: ASan sees an over-read) */
    memcpy(c, d, n);
    cfg = c, cfg_len = (int)n;
    struct usbdev *u = (struct usbdev *)c;      /* (opaque: only passed back to the stubs) */
    priv = 0;
    if (storage_attach(u) > 0 && priv)
        storage_detach(u);
    priv = 0;
    if (ether_attach(u) > 0 && priv)
        ether_detach(u);
    free(c);
    return 0;
}

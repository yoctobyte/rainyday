/* usbreset VID:PID: libusb_reset_device on the device, twice, each time
   then its product string read again (a control transfer: the device
   still answers, the same handle). For rumpusbtest.sh (ticket 0080):
   route A (Rainyday's backend) and route B (usbfs's USBDEVFS_RESET).
     cc -o usbreset usbreset.c -lusb-1.0 */
#include <stdio.h>
#include <stdlib.h>
#include <libusb.h>

int main(int argc, char **argv)
{
    unsigned vid, pid;
    if (argc != 2 || sscanf(argv[1], "%x:%x", &vid, &pid) != 2) {
        fprintf(stderr, "usage: usbreset VID:PID\n");
        return 2;
    }
    libusb_context *c;
    if (libusb_init(&c))
        return 1;
    libusb_device_handle *h = libusb_open_device_with_vid_pid(c, (uint16_t)vid, (uint16_t)pid);
    if (!h) {
        printf("usbreset: no %04x:%04x\n", vid, pid);
        return 1;
    }
    struct libusb_device_descriptor dd;
    libusb_get_device_descriptor(libusb_get_device(h), &dd);
    int bad = 0;
    for (int i = 1; i <= 2; i++) {
        int r = libusb_reset_device(h);
        unsigned char s[128] = "";
        int n = libusb_get_string_descriptor_ascii(h, dd.iProduct, s, sizeof s);
        printf("usbreset: reset %d: %s; product %s\n", i, r ? libusb_error_name(r) : "done", n > 0 ? (char *)s : "(none)");
        bad |= r != 0 || n <= 0;
    }
    libusb_close(h);
    libusb_exit(c);
    printf("usbreset: %s\n", bad ? "failed" : "ok");
    return bad;
}

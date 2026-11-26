/* libFuzzer: drivers/usbhid/hid.c as a hostile device drives it (0038):
   the first bytes a report descriptor, the rest reports */
#include "../../drivers/usbhid/hid.c"
#include <stdlib.h>
#include <stddef.h>

static void emit(void *a, int t, int c, int v) { (void)a, (void)t, (void)c, (void)v; }

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    if (n < 2)
        return 0;
    int dl = d[0] | (d[1] & 3) << 8;    /* the descriptor's length: up to 1023 */
    d += 2, n -= 2;
    if ((size_t)dl > n)
        dl = (int)n;
    static struct hid h;
    memset(&h, 0, sizeof h);
    if (hid_parse(&h, d, dl) < 0)
        return 0;
    for (size_t at = (size_t)dl; at < n;) {
        int rl = d[at++] & 63;
        if ((size_t)rl > n - at)
            rl = (int)(n - at);
        uint8_t *r = malloc(rl ? (size_t)rl : 1);    /* (exactly its length: ASan sees an over-read) */
        memcpy(r, d + at, (size_t)rl);
        hid_report(&h, r, rl, emit, 0);
        free(r);
        at += (size_t)rl;
    }
    return 0;
}

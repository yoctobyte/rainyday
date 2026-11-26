/* hid: see hid.h. Device Class Definition for HID 1.11, section 6.2.2
   (items) and the HID Usage Tables (pages 1 generic desktop, 7 keyboard,
   9 buttons). */
#include "hid.h"
#include <linux/input-event-codes.h>
#include <string.h>

/* keyboard page usages 0x00-0xE7 -> Linux key codes (as drivers/hid/hid-input.c) */
static const uint8_t keymap[232] = {
      0,  0,  0,  0, 30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38,
     50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44,  2,  3,
      4,  5,  6,  7,  8,  9, 10, 11, 28,  1, 14, 15, 57, 12, 13, 26,
     27, 43, 43, 39, 40, 41, 51, 52, 53, 58, 59, 60, 61, 62, 63, 64,
     65, 66, 67, 68, 87, 88, 99, 70,119,110,102,104,111,107,109,106,
    105,108,103, 69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71,
     72, 73, 82, 83, 86,127,116,117,183,184,185,186,187,188,189,190,
    191,192,193,194,134,138,130,132,128,129,131,137,133,135,136,113,
    115,114,  0,  0,  0,121,  0, 89, 93,124, 92, 94, 95,  0,  0,  0,
    122,123, 90, 91, 85,  0,  0,  0,  0,  0,  0,  0,111,  0,  0,  0,
      0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
      0,  0,  0,  0,  0,  0,179,180,  0,  0,  0,  0,  0,  0,  0,  0,
      0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
      0,  0,  0,  0,  0,  0,  0,  0,111,  0,  0,  0,  0,  0,  0,  0,
     29, 42, 56,125, 97, 54,100,126,
};

int hid_usage_key(int usage) { return usage >= 0 && usage < 232 ? keymap[usage] : 0; }

static int wanted(int page, int usage)
{
    return page == 7 || page == 9 || (page == 1 && (usage == 0x30 || usage == 0x31 || usage == 0x38));
}

int hid_parse(struct hid *h, const uint8_t *d, int len)
{
    memset(h, 0, sizeof *h);
    struct { uint16_t page; int32_t min, max; uint32_t umax; uint16_t size, count; uint8_t id; } g, stack[4];
    int sp = 0;
    uint32_t usages[32];
    int nu = 0;
    uint32_t umin = 0, umax = 0;
    int have_range = 0;
    uint16_t bits[256];                 /* per report ID: bits so far */
    memset(&g, 0, sizeof g);
    memset(bits, 0, sizeof bits);
    for (int i = 0; i < len;) {
        uint8_t b = d[i];
        if (b == 0xFE) {                /* long item */
            i += 3 + (i + 1 < len ? d[i + 1] : 0);
            continue;
        }
        int n = (b & 3) == 3 ? 4 : (b & 3), type = b >> 2 & 3, tag = b >> 4;
        if (i + 1 + n > len)
            break;
        uint32_t u = 0;
        for (int k = 0; k < n; k++)
            u |= (uint32_t)d[i + 1 + k] << (8 * k);
        int32_t s = n == 1 ? (int8_t)u : n == 2 ? (int16_t)u : (int32_t)u;
        i += 1 + n;
        if (type == 1) {                /* global */
            switch (tag) {
            case 0: g.page = (uint16_t)u; break;
            case 1: g.min = s; break;
            case 2: g.max = s, g.umax = u; break;
            case 7: g.size = (uint16_t)u; break;
            case 8: g.id = (uint8_t)u; h->ids = 1; break;
            case 9: g.count = (uint16_t)u; break;
            case 10: if (sp < 4) stack[sp++] = g; break;
            case 11: if (sp > 0) g = stack[--sp]; break;
            }
        } else if (type == 2) {         /* local */
            uint32_t full = n == 4 ? u : (uint32_t)g.page << 16 | u;
            if (tag == 0 && nu < 32)
                usages[nu++] = full;
            else if (tag == 1)
                umin = full, have_range = 1;
            else if (tag == 2)
                umax = full, have_range = 1;
        } else if (type == 0) {         /* main */
            if (tag == 8 && g.min >= 0 && g.max < g.min)   /* (a maximum like 0xFF: unsigned then) */
                g.max = (int32_t)g.umax;
            if (tag == 8) {             /* input */
                uint16_t at = bits[g.id];
                bits[g.id] = (uint16_t)(at + (uint32_t)g.size * g.count);  /* (unsigned: a device's sizes, 0038) */
                if (!(u & 1)) {         /* not constant */
                    if (!(u & 2)) {     /* an array: usages that are pressed */
                        uint32_t first = have_range ? umin : nu ? usages[0] : 0;
                        uint32_t last = have_range ? umax : nu ? usages[nu - 1] : 0;
                        if (h->n < HID_MAX_FIELDS && (first >> 16) == 7 && g.count <= 16) {
                            struct hid_field *f = &h->f[h->n++];
                            f->page = 7;
                            f->usage = (uint16_t)first;
                            f->usage_max = (uint16_t)last;
                            f->id = g.id, f->bit = at, f->size = g.size, f->count = g.count;
                            f->min = g.min, f->max = g.max, f->array = 1;
                            h->keys = 1;
                        }
                    } else {
                        for (int k = 0; k < g.count; k++) {
                            uint32_t us = have_range ? umin + (uint32_t)k
                                        : nu ? usages[k < nu ? k : nu - 1] : 0;
                            if (have_range && us > umax)
                                break;
                            int page = (int)(us >> 16), usage = (int)(us & 0xFFFF);
                            if (!wanted(page, usage) || h->n >= HID_MAX_FIELDS)
                                continue;
                            struct hid_field *f = &h->f[h->n++];
                            f->page = (uint16_t)page;
                            f->usage = (uint16_t)usage;
                            f->id = g.id;
                            f->bit = (uint16_t)(at + (uint32_t)g.size * (uint32_t)k);
                            f->size = g.size, f->count = 1;
                            f->min = g.min, f->max = g.max, f->relative = (u & 4) != 0;
                            if (page == 7 || page == 9)
                                h->keys = 1;
                            else if (usage != 0x38 && f->relative)
                                h->rel_xy = 1;
                            else if (usage != 0x38) {
                                h->abs_xy = 1;
                                int64_t r = (int64_t)g.max - g.min;     /* (any two int32s: 0038) */
                                if (r > h->abs_max)
                                    h->abs_max = r > 0x7FFFFFFF ? 0x7FFFFFFF : (int)r;
                            }
                        }
                    }
                }
            }
            nu = 0;                     /* locals end with each main item */
            have_range = 0;
        }
    }
    return h->n ? 0 : -1;
}

static int32_t field(const uint8_t *r, int len, int bit, int size, int sign)
{
    uint32_t v = 0;
    for (int k = 0; k < size && k < 32; k++) {
        int at = bit + k;
        if (at / 8 >= len)
            break;
        v |= (uint32_t)(r[at / 8] >> (at % 8) & 1) << k;
    }
    if (sign && size > 0 && size < 32 && (v >> (size - 1) & 1))       /* (a size of 0: no sign bit, 0038) */
        v |= ~0u << size;
    return (int32_t)v;
}

static int button(int usage)
{
    static const int b[] = { 0, BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA, BTN_FORWARD, BTN_BACK, BTN_TASK };
    return usage > 0 && usage < 9 ? b[usage] : 0;
}

void hid_report(struct hid *h, const uint8_t *r, int len, void (*emit)(void *, int, int, int), void *arg)
{
    int id = 0;
    if (h->ids) {
        if (len < 1)
            return;
        id = r[0];
        r++, len--;
    }
    for (int i = 0; i < h->n; i++) {
        struct hid_field *f = &h->f[i];
        if (f->id != id)
            continue;
        if (f->array) {
            uint8_t now[16];
            for (int k = 0; k < f->count; k++) {        /* the value is an index into the usages */
                int32_t v = field(r, len, f->bit + f->size * k, f->size, f->min < 0);
                int64_t u = v < f->min || v > f->max ? 0 : (int64_t)f->usage + ((int64_t)v - f->min);   /* (64-bit: 0038) */
                now[k] = u > 0 && u <= f->usage_max && u < 256 ? (uint8_t)u : 0;
            }
            if (f->count && now[0] == 1)        /* ErrorRollOver: too many keys */
                continue;
            for (int k = 0; k < f->count; k++) {        /* gone: released */
                int u = h->prev[i][k];
                if (u > 3 && !memchr(now, u, f->count) && hid_usage_key(u))
                    emit(arg, EV_KEY, hid_usage_key(u), 0);
            }
            for (int k = 0; k < f->count; k++) {        /* new: pressed */
                int u = now[k];
                if (u > 3 && !memchr(h->prev[i], u, f->count) && hid_usage_key(u))
                    emit(arg, EV_KEY, hid_usage_key(u), 1);
            }
            memcpy(h->prev[i], now, f->count);
            continue;
        }
        int32_t v = field(r, len, f->bit, f->size, f->min < 0);
        if (f->page == 7) {
            int key = hid_usage_key(f->usage);
            if (key && (v != 0) != (h->prev[i][0] != 0))
                emit(arg, EV_KEY, key, v != 0);
            h->prev[i][0] = v != 0;
        } else if (f->page == 9) {
            int key = button(f->usage);
            if (key && (v != 0) != (h->prev[i][0] != 0))
                emit(arg, EV_KEY, key, v != 0);
            h->prev[i][0] = v != 0;
        } else if (f->usage == 0x38) {
            if (v)
                emit(arg, EV_REL, REL_WHEEL, v);
        } else if (f->relative) {
            if (v)
                emit(arg, EV_REL, f->usage == 0x30 ? REL_X : REL_Y, v);
        } else {
            /* (64-bit, then clamped: a hostile descriptor's minimum and value
               differ by more than an int holds: 0038's fuzzer) */
            int64_t d = (int64_t)v - f->min;
            emit(arg, EV_ABS, f->usage == 0x30 ? ABS_X : ABS_Y,
                 d < 0 ? 0 : d > INT32_MAX ? INT32_MAX : (int32_t)d);
        }
    }
}

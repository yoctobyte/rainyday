/* hid: a USB HID report descriptor read into the fields a keyboard, mouse
   or tablet needs, and reports turned into Linux input events. */
#ifndef HID_H
#define HID_H

#include <stdint.h>

#define HID_MAX_FIELDS 64

struct hid_field {
    uint16_t page, usage;               /* variable: its usage; array: the first of its range */
    uint16_t usage_max;                 /* array: the last */
    uint8_t id;                         /* report ID (0: none) */
    uint16_t bit, size, count;          /* where in the report (after the ID byte) */
    int32_t min, max;                   /* logical range */
    uint8_t array, relative;
};

struct hid {
    struct hid_field f[HID_MAX_FIELDS];
    int n, ids;                         /* fields; whether reports carry an ID */
    int keys, rel_xy, abs_xy, abs_max;  /* what it has */
    uint8_t prev[HID_MAX_FIELDS][16];   /* arrays: the usages last reported */
};

int hid_parse(struct hid *h, const uint8_t *d, int len);       /* 0, or -1: nothing we use */

/* a report's events: emit(type, code, value) with Linux codes (EV_KEY,
   EV_REL, EV_ABS); the caller syncs after */
void hid_report(struct hid *h, const uint8_t *r, int len, void (*emit)(void *, int, int, int), void *arg);

int hid_usage_key(int usage);           /* keyboard page usage -> KEY_*, 0: none */

#endif

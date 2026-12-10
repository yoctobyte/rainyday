/* xclipmini: a host program's side of X's CLIPBOARD, for not-x11's test
   (tools/not-x11-test.sh): "set TEXT" owns it and serves TEXT as
   UTF8_STRING until another takes it (then ends); "setbig N" the same with
   N bytes (lines "line K" numbered from 1, cut at N) in INCR's pieces of
   4096 (as GTK's and Qt's owners do with large ones); "setimg FILE" the
   file as image/png (TARGETS answered: TARGETS, image/png), in INCR's
   pieces too; "get [TARGET]" prints
   what its owner gives as TARGET (UTF8_STRING; or STRING), "none" when
   there is no owner or it refuses.
     cc -O2 -o xclipmini tools/xclipmini.c $(pkg-config --cflags --libs xcb) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xcb/xcb.h>

static xcb_connection_t *x;

static xcb_atom_t atom(const char *n)
{
    xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(x, xcb_intern_atom(x, 0, (uint16_t)strlen(n), n), 0);
    xcb_atom_t a = r ? r->atom : 0;
    free(r);
    return a;
}

int main(int argc, char **argv)
{
    int img = argc > 1 && !strcmp(argv[1], "setimg");
    int big = (argc > 1 && !strcmp(argv[1], "setbig")) || img;
    if (argc < 2 || (strcmp(argv[1], "set") && strcmp(argv[1], "get") && !big) || ((!strcmp(argv[1], "set") || big) && argc < 3)) {
        fprintf(stderr, "usage: xclipmini set TEXT | setbig N | setimg FILE | get [TARGET]\n");
        return 2;
    }
    x = xcb_connect(0, 0);
    if (xcb_connection_has_error(x))
        return 1;
    xcb_screen_t *s = xcb_setup_roots_iterator(xcb_get_setup(x)).data;
    xcb_window_t w = xcb_generate_id(x);
    uint32_t ev = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(x, 0, w, s->root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, 0, XCB_CW_EVENT_MASK, &ev);
    xcb_atom_t clip = atom("CLIPBOARD"), utf8 = atom("UTF8_STRING"), prop = atom("XCLIPMINI");
    if (!strcmp(argv[1], "set") || big) {
        const char *t = argv[2];
        size_t tn = strlen(t), sent = 0;
        char *bt = 0;
        xcb_window_t to = 0;            /* (an INCR transfer going on: its requestor, property) */
        xcb_atom_t to_prop = 0, incr = atom("INCR"), png = atom("image/png"), targets = atom("TARGETS"),
                   dtype = img ? png : utf8;
        if (img) {
            FILE *f = fopen(argv[2], "rb");
            bt = malloc(64 << 20);
            tn = f && bt ? fread(bt, 1, 64 << 20, f) : 0;
            if (f)
                fclose(f);
            t = bt;
        } else if (big) {
            tn = (size_t)strtoul(argv[2], 0, 10);
            bt = malloc(tn + 32);
            size_t k = 0;
            for (unsigned line = 1; bt && k < tn; line++)
                k += (size_t)sprintf(bt + k, "line %u\n", line);
            t = bt;
        }
        xcb_set_selection_owner(x, w, clip, XCB_CURRENT_TIME);
        xcb_flush(x);
        printf("set\n");
        fflush(stdout);
        xcb_generic_event_t *e;
        while ((e = xcb_wait_for_event(x))) {
            int type = e->response_type & 0x7F;
            if (type == XCB_SELECTION_CLEAR && !to)
                return 0;
            if (type == XCB_PROPERTY_NOTIFY && to) {    /* (the requestor took a piece: the next; an empty one ends it) */
                xcb_property_notify_event_t *pe = (xcb_property_notify_event_t *)e;
                if (pe->window == to && pe->atom == to_prop && pe->state == XCB_PROPERTY_DELETE) {
                    uint32_t n = tn - sent > 4096 ? 4096 : (uint32_t)(tn - sent);
                    xcb_change_property(x, XCB_PROP_MODE_REPLACE, to, to_prop, dtype, 8, n, t + sent);
                    sent += n;
                    if (!n)
                        to = 0;
                    xcb_flush(x);
                }
            }
            if (type == XCB_SELECTION_REQUEST) {
                xcb_selection_request_event_t *r = (xcb_selection_request_event_t *)e;
                xcb_selection_notify_event_t n = { XCB_SELECTION_NOTIFY, 0, 0, r->time, r->requestor, r->selection,
                                                   r->target, r->property };
                if (r->target == targets && img) {
                    xcb_atom_t tl[2] = { targets, png };
                    xcb_change_property(x, XCB_PROP_MODE_REPLACE, r->requestor, r->property, XCB_ATOM_ATOM, 32, 2, tl);
                } else if (r->target == dtype && big) {
                    uint32_t ev2 = XCB_EVENT_MASK_PROPERTY_CHANGE, size = (uint32_t)tn;
                    xcb_change_window_attributes(x, r->requestor, XCB_CW_EVENT_MASK, &ev2);
                    xcb_change_property(x, XCB_PROP_MODE_REPLACE, r->requestor, r->property, incr, 32, 1, &size);
                    to = r->requestor, to_prop = r->property, sent = 0;
                } else if (r->target == utf8)
                    xcb_change_property(x, XCB_PROP_MODE_REPLACE, r->requestor, r->property, utf8, 8,
                                        (uint32_t)tn, t);
                else
                    n.property = XCB_NONE;
                xcb_send_event(x, 0, r->requestor, 0, (const char *)&n);
                xcb_flush(x);
            }
            free(e);
        }
        return 1;
    }
    xcb_atom_t target = argc > 2 ? atom(argv[2]) : utf8;
    xcb_convert_selection(x, w, clip, target, prop, XCB_CURRENT_TIME);
    xcb_flush(x);
    xcb_generic_event_t *e;
    while ((e = xcb_wait_for_event(x))) {
        if ((e->response_type & 0x7F) == XCB_SELECTION_NOTIFY) {
            xcb_selection_notify_event_t *n = (xcb_selection_notify_event_t *)e;
            if (n->property == XCB_NONE) {
                printf("none\n");
                return 0;
            }
            xcb_get_property_reply_t *p = xcb_get_property_reply(x, xcb_get_property(x, 1, w, prop, XCB_GET_PROPERTY_TYPE_ANY, 0, 1 << 20), 0);
            if (p)
                fwrite(xcb_get_property_value(p), 1, (size_t)xcb_get_property_value_length(p), stdout);
            printf("\n");
            return 0;
        }
        free(e);
    }
    return 1;
}

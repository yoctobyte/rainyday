/* uac: USB Audio Class 1 sound cards as ALSA cards (uac.h).
   The audio control interface's terminals and units say which feature
   unit is playback's (its source a USB streaming input terminal) and
   which capture's (it leads to a USB streaming output terminal); each
   gives a volume (its dB range from GET_MIN/MAX/RES, 1/256 dB) and a
   switch (mute). Each streaming interface's alternate settings give the
   formats (type I PCM), channels and rates; a stream starts on the one
   that holds what the program chose, its rate set on the endpoint when it
   has the control. Playback: an isochronous OUT stream whose packets
   carry the rate's frames (44.1 kHz: 44 a millisecond, every tenth 45);
   capture: the IN packets' frames as they come.
   Not yet: UAC 2 (high-speed sound cards' class: clock entities, 32-bit
   requests), asynchronous playback's feedback endpoint (the rate is the
   nominal one; such a device's clock and ours drift apart slowly), the
   mixer and selector units' own controls. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sound/asound.h>
#include "../lib/alsa.h"
#include "uac.h"

#define MAX_ALT 16
#define MAX_UNIT 32
#define OUT_PK 8                        /* packets a transfer (8 ms at full speed) */
#define OUT_URBS 4
#define IN_PK 8
#define IN_URBS 4

struct alt {
    int ifno, alt;
    int in;                             /* capture */
    int nch, bytes, bits;
    unsigned rates[16];
    int nrates;
    uint8_t ep[9];                      /* its data endpoint's descriptor */
    int freq_ctl;                       /* the endpoint takes SET_CUR sampling frequency */
};

struct unit {
    int id, kind;                       /* 2 input terminal, 3 output terminal, 4 mixer, 5 selector, 6 feature */
    int type;                           /* a terminal's wTerminalType */
    int src[8], nsrc;
    int csize;                          /* feature: bControlSize */
    uint8_t ctl[9][2];                  /* feature: bmaControls (0: master, then each channel) */
    int nctl;
};

struct ctlmap {                         /* an ALSA control on a feature unit */
    int fu, cs;                         /* cs 1 mute, 2 volume */
    int chan[8], n;                     /* the unit's channel of each value (0: master) */
    int rawmin, res;
};

struct card {
    struct usbdev *u;
    struct alsa_card *ac;
    int ac_if;
    struct alt alt[MAX_ALT];
    int nalt;
    struct unit unit[MAX_UNIT];
    int nunit;
    struct ctlmap map[ALSA_MAX_CTL];
    int nmap;
    int pps;                            /* packets a second (full speed: 1000) */
    struct alt *on[2];                  /* the setting each stream runs on */
    unsigned rate[2];
    unsigned fbytes[2];
    unsigned acc;                       /* playback: the rate's remainder over the packets */
    unsigned long pk[2], bytes[2];      /* this stream's packets and bytes */
    long err0[2];                       /* usbdev_iso_errors at its start */
};

static struct card *cards[UAC_MAX];

int uac_preopen(void) { return alsa_preopen(); }

static int le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static unsigned le24(const uint8_t *p) { return (unsigned)(p[0] | p[1] << 8 | p[2] << 16); }

static struct unit *unit_by_id(struct card *c, int id)
{
    for (int i = 0; i < c->nunit; i++)
        if (c->unit[i].id == id)
            return &c->unit[i];
    return 0;
}

/* id's sources reach an input terminal of type t (depth-limited) */
static int up_to(struct card *c, int id, int t, int depth)
{
    struct unit *x = unit_by_id(c, id);
    if (!x || depth > 8)
        return 0;
    if (x->kind == 2)
        return x->type == t;
    for (int i = 0; i < x->nsrc; i++)
        if (up_to(c, x->src[i], t, depth + 1))
            return 1;
    return 0;
}
/* id leads to an output terminal of type t */
static int down_to(struct card *c, int id, int t, int depth)
{
    if (depth > 8)
        return 0;
    for (int i = 0; i < c->nunit; i++) {
        struct unit *x = &c->unit[i];
        for (int j = 0; j < x->nsrc; j++)
            if (x->src[j] == id) {
                if (x->kind == 3 ? x->type == t : down_to(c, x->id, t, depth + 1))
                    return 1;
            }
    }
    return 0;
}

static void add_rate(struct alt *a, unsigned r)
{
    if (a->nrates < 16 && r)
        a->rates[a->nrates++] = r;
}

/* the configuration's audio function: 1 found (UAC 1) */
static int parse(struct card *c, const uint8_t *d, int len)
{
    static const unsigned std[] = { 8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000 };
    int ifno = -1, alt = 0, cls = 0, sub = 0, found = 0;
    struct alt *a = 0;
    c->ac_if = -1;
    for (int i = 0; i + 2 <= len && d[i] >= 2 && i + d[i] <= len; i += d[i]) {
        const uint8_t *x = d + i;
        int l = x[0];
        if (x[1] == 4 && l >= 9) {      /* interface */
            ifno = x[2];
            alt = x[3];
            cls = x[5];
            sub = x[6];
            a = 0;
            if (cls == 1 && sub == 1) {
                if (x[7] == 0x20) {
                    printf("usbhid: port %d: a USB Audio Class 2 device: not yet\n", usbdev_port(c->u));
                    return 0;
                }
                if (c->ac_if < 0)
                    c->ac_if = ifno;
            }
            if (cls == 1 && sub == 2 && alt > 0 && c->nalt < MAX_ALT) {
                a = &c->alt[c->nalt];
                memset(a, 0, sizeof *a);
                a->ifno = ifno;
                a->alt = alt;
            }
            continue;
        }
        if (cls != 1)
            continue;
        if (x[1] == 0x24 && sub == 1 && ifno == c->ac_if && l >= 4 && c->nunit < MAX_UNIT) {
            struct unit *u = &c->unit[c->nunit];
            memset(u, 0, sizeof *u);
            u->id = x[3];
            u->kind = x[2];
            switch (x[2]) {
            case 2:                     /* input terminal */
                if (l < 8)
                    continue;
                u->type = le16(x + 4);
                break;
            case 3:                     /* output terminal */
                if (l < 9)
                    continue;
                u->type = le16(x + 4);
                u->src[u->nsrc++] = x[7];
                break;
            case 4:                     /* mixer */
            case 5:                     /* selector */
                for (int k = 0; k < x[4] && k < 8 && 5 + k < l; k++)
                    u->src[u->nsrc++] = x[5 + k];
                break;
            case 6:                     /* feature */
                if (l < 7 || !x[5])
                    continue;
                u->src[u->nsrc++] = x[4];
                u->csize = x[5];
                for (int k = 0; 6 + (k + 1) * u->csize <= l - 1 && k < 9; k++) {
                    u->ctl[k][0] = x[6 + k * u->csize];
                    u->ctl[k][1] = u->csize > 1 ? x[7 + k * u->csize] : 0;
                    u->nctl = k + 1;
                }
                break;
            default:
                continue;
            }
            c->nunit++;
            continue;
        }
        if (!a)
            continue;
        if (x[1] == 0x24 && x[2] == 1 && l >= 7) {          /* AS_GENERAL */
            if (le16(x + 5) != 1 && le16(x + 5) != 2)       /* (PCM, PCM8 only) */
                a->bytes = -1;
        } else if (x[1] == 0x24 && x[2] == 2 && l >= 8 && x[3] == 1 && a->bytes >= 0) {   /* format type I */
            a->nch = x[4];
            a->bytes = x[5];
            a->bits = x[6];
            if (x[7] == 0 && l >= 14) { /* continuous: the standard rates within */
                unsigned lo = le24(x + 8), hi = le24(x + 11);
                for (unsigned k = 0; k < sizeof std / sizeof std[0]; k++)
                    if (std[k] >= lo && std[k] <= hi)
                        add_rate(a, std[k]);
            } else
                for (int k = 0; k < x[7] && 8 + 3 * k + 3 <= l; k++)
                    add_rate(a, le24(x + 8 + 3 * k));
        } else if (x[1] == 5 && l >= 7 && (x[3] & 3) == 1 && ((x[3] >> 4) & 3) != 1 && !a->ep[0]) {   /* iso data */
            memcpy(a->ep, x, l < 9 ? (size_t)l : 9);
            a->in = (x[2] & 0x80) != 0;
        } else if (x[1] == 0x25 && x[2] == 1 && l >= 4 && a->ep[0]) {
            a->freq_ctl = x[3] & 1;
        }
        if (a->ep[0] && a->nch && a->bytes > 0 && a->nrates && a == &c->alt[c->nalt]) {
            c->nalt++;
            found = 1;
        }
    }
    return found && c->ac_if >= 0;
}

static int fmt_of(const struct alt *a)
{
    switch (a->bytes) {
    case 1: return SNDRV_PCM_FORMAT_S8;
    case 2: return SNDRV_PCM_FORMAT_S16_LE;
    case 3: return SNDRV_PCM_FORMAT_S24_3LE;
    case 4: return SNDRV_PCM_FORMAT_S32_LE;
    }
    return -1;
}

static void caps_of(struct card *c, int in, struct alsa_caps *k)
{
    memset(k, 0, sizeof *k);
    k->ch_min = 255;
    for (int i = 0; i < c->nalt; i++) {
        struct alt *a = &c->alt[i];
        if (a->in != in || fmt_of(a) < 0)
            continue;
        k->formats |= 1ull << fmt_of(a);
        k->ch_min = (unsigned)a->nch < k->ch_min ? (unsigned)a->nch : k->ch_min;
        k->ch_max = (unsigned)a->nch > k->ch_max ? (unsigned)a->nch : k->ch_max;
        for (int j = 0; j < a->nrates; j++) {
            int have = 0;
            for (int m = 0; m < k->nrates; m++)
                have |= k->rates[m] == a->rates[j];
            if (!have && k->nrates < 16)
                k->rates[k->nrates++] = a->rates[j];
        }
    }
}

/* ---- the mixer ---- */

static int fu_get(struct card *c, int req, int fu, int cs, int ch, int len, int *v)
{
    uint8_t b[2] = { 0, 0 };
    if (usbdev_control(c->u, 0xA1, req, cs << 8 | ch, fu << 8 | c->ac_if, b, len) < 0)
        return -1;
    *v = len == 1 ? b[0] : (int16_t)(b[0] | b[1] << 8);
    return 0;
}
static int fu_set(struct card *c, int fu, int cs, int ch, int len, int v)
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    return usbdev_control(c->u, 0x21, 0x01, cs << 8 | ch, fu << 8 | c->ac_if, b, len) < 0 ? -1 : 0;
}

/* a feature unit's volume and mute as controls named what (PCM Playback, Mic Capture) */
static void add_controls(struct card *c, struct unit *f, const char *what, struct alsa_ctl *ctl, long *vals, int *nv)
{
    for (int cs = 2; cs >= 1; cs--) {   /* (volume first, then the switch: as Linux lists them) */
        int bit = cs == 1 ? 1 : 2;
        int chans[8], n = 0;
        if (f->nctl > 0 && (f->ctl[0][0] & bit))
            chans[n++] = 0;
        else
            for (int k = 1; k < f->nctl && n < 8; k++)
                if (f->ctl[k][0] & bit)
                    chans[n++] = k;
        if (!n || c->nmap >= ALSA_MAX_CTL)
            continue;
        struct ctlmap *m = &c->map[c->nmap];
        struct alsa_ctl *k = &ctl[c->nmap];
        memset(m, 0, sizeof *m);
        memset(k, 0, sizeof *k);
        m->fu = f->id;
        m->cs = cs;
        memcpy(m->chan, chans, sizeof chans);
        m->n = n;
        k->count = n;
        if (cs == 2) {
            int lo, hi, res;
            if (fu_get(c, 0x82, f->id, 2, chans[0], 2, &lo) < 0 || fu_get(c, 0x83, f->id, 2, chans[0], 2, &hi) < 0 ||
                fu_get(c, 0x84, f->id, 2, chans[0], 2, &res) < 0 || hi <= lo)
                continue;
            if (res <= 0)
                res = 1;
            m->rawmin = lo;
            m->res = res;
            snprintf(k->name, sizeof k->name, "%s Volume", what);
            k->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
            k->min = 0;
            k->max = (hi - lo) / res;
            k->step = 1;
            k->db = 1;
            k->db_min = lo * 100 / 256;
            k->db_max = hi * 100 / 256;
            for (int j = 0; j < n; j++) {
                int v;
                vals[(*nv)++] = fu_get(c, 0x81, f->id, 2, chans[j], 2, &v) < 0 ? k->max : (v - lo) / res;
            }
        } else {
            snprintf(k->name, sizeof k->name, "%s Switch", what);
            k->type = SNDRV_CTL_ELEM_TYPE_BOOLEAN;
            k->max = 1;
            for (int j = 0; j < n; j++) {
                int v;
                vals[(*nv)++] = fu_get(c, 0x81, f->id, 1, chans[j], 1, &v) < 0 ? 1 : !v;
            }
        }
        c->nmap++;
    }
}

static int ctl_set(void *drv, int i, const long *v)
{
    struct card *c = drv;
    struct ctlmap *m = &c->map[i];
    for (int j = 0; j < m->n; j++) {
        int r = m->cs == 2 ? fu_set(c, m->fu, 2, m->chan[j], 2, m->rawmin + (int)v[j] * m->res)
                           : fu_set(c, m->fu, 1, m->chan[j], 1, !v[j]);
        if (r < 0)
            return -EIO;
    }
    return 0;
}

/* ---- the streams ---- */

static void fill(void *arg, uint8_t *buf, int *lens, int npk, int pkmax)
{
    struct card *c = arg;
    unsigned fb = c->fbytes[ALSA_PLAY];
    for (int i = 0; i < npk; i++) {
        c->acc += c->rate[ALSA_PLAY];
        unsigned n = c->acc / (unsigned)c->pps;
        c->acc %= (unsigned)c->pps;
        if (n * fb > (unsigned)pkmax)
            n = (unsigned)pkmax / fb;
        alsa_pull(c->ac, buf, n);
        lens[i] = (int)(n * fb);
        c->pk[ALSA_PLAY]++;
        c->bytes[ALSA_PLAY] += n * fb;
        buf += n * fb;
    }
}

static int start(void *drv, int st, unsigned rate, unsigned ch, int format)
{
    struct card *c = drv;
    struct alt *a = 0;
    for (int i = 0; i < c->nalt && !a; i++) {
        struct alt *x = &c->alt[i];
        if (x->in != (st == ALSA_CAPT) || (unsigned)x->nch != ch || fmt_of(x) != format)
            continue;
        for (int j = 0; j < x->nrates; j++)
            if (x->rates[j] == rate)
                a = x;
    }
    if (!a || usbdev_set_interface(c->u, a->ifno, a->alt) < 0)
        return -EIO;
    if (a->freq_ctl) {
        uint8_t f[3] = { (uint8_t)rate, (uint8_t)(rate >> 8), (uint8_t)(rate >> 16) };
        usbdev_control(c->u, 0x22, 0x01, 0x0100, a->ep[2], f, 3);   /* (a device without it at this rate: its own) */
    }
    int ival = a->ep[6] ? a->ep[6] : 1;
    c->pps = usbdev_speed(c->u) >= 3 ? 8000 >> (ival - 1 < 3 ? ival - 1 : 3) : 1000;
    c->on[st] = a;
    c->pk[st] = c->bytes[st] = 0;
    c->err0[st] = usbdev_iso_errors(c->u);
    printf("usbhid: card %d: %s %u Hz, %u ch, %d-byte samples: interface %d setting %d, endpoint %02x (%d bytes)%s\n",
           alsa_card_num(c->ac), st ? "capture" : "playback", rate, ch, a->bytes, a->ifno, a->alt, a->ep[2],
           le16(a->ep + 4) & 0x7FF, a->freq_ctl ? ", rate set" : "");
    c->rate[st] = rate;
    c->fbytes[st] = ch * (unsigned)a->bytes;
    int r;
    if (st == ALSA_PLAY) {
        c->acc = 0;
        alsa_set_delay(c->ac, st, (unsigned)((unsigned long)rate * OUT_PK * OUT_URBS / (unsigned)c->pps));
        r = usbdev_iso_out_stream(c->u, a->ep, OUT_PK, OUT_URBS, fill, c);
    } else
        r = usbdev_iso_in_stream(c->u, a->ep, IN_PK, IN_URBS);
    if (r < 0) {
        usbdev_set_interface(c->u, a->ifno, 0);
        c->on[st] = 0;
        return -EIO;
    }
    return 0;
}

static void stop(void *drv, int st)
{
    struct card *c = drv;
    struct alt *a = c->on[st];
    if (!a)
        return;
    c->on[st] = 0;
    printf("usbhid: card %d: %s stopped: %lu packets, %lu bytes, %ld iso packets in error\n", alsa_card_num(c->ac),
           st ? "capture" : "playback", c->pk[st], c->bytes[st], usbdev_iso_errors(c->u) - c->err0[st]);
    usbdev_stream_stop(c->u, a->ep[2]);
    usbdev_set_interface(c->u, a->ifno, 0);
}

static const struct alsa_ops ops = { start, stop, ctl_set };

int uac_report(struct usbdev *u, int ep, const uint8_t *buf, int len)
{
    for (int i = 0; i < UAC_MAX; i++) {
        struct card *c = cards[i];
        if (!c || c->u != u || !c->on[ALSA_CAPT] || c->on[ALSA_CAPT]->ep[2] != ep)
            continue;
        c->pk[ALSA_CAPT]++;
        c->bytes[ALSA_CAPT] += (unsigned long)len;
        if (len > 0 && c->fbytes[ALSA_CAPT])
            alsa_push(c->ac, buf, (unsigned)len / c->fbytes[ALSA_CAPT]);
        return 1;
    }
    return 0;
}

int uac_attach(struct usbdev *u)
{
    int len;
    const uint8_t *d = usbdev_config_desc(u, &len);
    int slot = 0;
    while (slot < UAC_MAX && cards[slot])
        slot++;
    if (slot == UAC_MAX)
        return 0;
    struct card *c = calloc(1, sizeof *c);
    if (!c)
        return 0;
    c->u = u;
    if (!parse(c, d, len)) {
        free(c);
        return 0;
    }
    struct alsa_caps play, capt;
    caps_of(c, 0, &play);
    caps_of(c, 1, &capt);
    struct alsa_ctl ctl[ALSA_MAX_CTL];
    long vals[ALSA_MAX_CTL * 8];
    int nv = 0;
    for (int i = 0; i < c->nunit; i++) {
        struct unit *f = &c->unit[i];
        if (f->kind != 6)
            continue;
        if (up_to(c, f->id, 0x0101, 0))                     /* from the host: playback */
            add_controls(c, f, "PCM Playback", ctl, vals, &nv);
        else if (down_to(c, f->id, 0x0101, 0))              /* to the host: capture */
            add_controls(c, f, "Mic Capture", ctl, vals, &nv);
    }
    const uint8_t *dd = usbdev_device_desc(u);
    char prod[64] = "", vend[64] = "", id[16], longname[160], comp[32];
    if (usbdev_string(u, dd[15], prod, sizeof prod) <= 0)
        snprintf(prod, sizeof prod, "USB Audio (%04x:%04x)", le16(dd + 8), le16(dd + 10));
    usbdev_string(u, dd[14], vend, sizeof vend);
    int k = 0;
    for (const char *p = prod; *p && k < 15; p++)
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))
            id[k++] = *p;
    id[k] = 0;
    if (!k)
        snprintf(id, sizeof id, "USB");
    snprintf(longname, sizeof longname, "%.40s%s%.40s at usb-rainyday-%d, %s speed", vend, vend[0] ? " " : "", prod,
             usbdev_port(u), usbdev_speed(u) >= 3 ? "high" : "full");
    snprintf(comp, sizeof comp, "USB%04x:%04x", le16(dd + 8), le16(dd + 10));
    struct alsa_names nm = { id, "USB-Audio", prod, longname, "USB Mixer", comp, usbdev_kernel_fd(c->u), c->ac_if };
    c->ac = alsa_card_new(&nm, &play, &capt, ctl, c->nmap, vals, &ops, c);
    if (!c->ac) {
        fprintf(stderr, "usbhid: port %d: %s: no sound card: %s\n", usbdev_port(u), prod, strerror(errno));
        free(c);
        return 0;
    }
    cards[slot] = c;
    char what[96] = "";
    int w = 0;
    for (int st = 0; st < 2; st++) {
        struct alsa_caps *x = st ? &capt : &play;
        if (!x->formats)
            continue;
        unsigned hi = 0;
        for (int j = 0; j < x->nrates; j++)
            hi = x->rates[j] > hi ? x->rates[j] : hi;
        w += snprintf(what + w, sizeof what - (size_t)w, "%s%s %u-%u ch up to %u Hz", w ? ", " : "",
                      st ? "capture" : "playback", x->ch_min, x->ch_max, hi);
    }
    printf("usbhid: port %d: sound card %s (UAC 1; %s; %d controls), card %d\n", usbdev_port(u), prod, what, c->nmap,
           alsa_card_num(c->ac));
    return 1;
}

void uac_detach(struct usbdev *u)
{
    for (int i = 0; i < UAC_MAX; i++) {
        struct card *c = cards[i];
        if (!c || c->u != u)
            continue;
        printf("usbhid: port %d: sound card %d gone\n", usbdev_port(u), alsa_card_num(c->ac));
        c->on[0] = c->on[1] = 0;        /* (the device is gone: no stopping it) */
        alsa_card_free(c->ac);
        cards[i] = 0;
        free(c);
    }
}

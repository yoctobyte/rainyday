/* alsa: a sound card as Linux's ALSA shows it (alsa.h). The parameters'
   refinement follows the kernel's (sound/core/pcm_native.c, pcm_lib.c):
   the same intervals, the same rules, run until nothing changes, so that
   alsa-lib's own narrowing meets what it expects. Positions as the
   kernel's: hw_ptr and appl_ptr counted up to the boundary, avail from
   them, an xrun when avail reaches stop_threshold. alsa-lib's mmap of the
   status and control pages is refused: it falls back to SYNC_PTR. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sound/asound.h>
#include <rainyday/drihost.h>
#include "alsa.h"

#define MAX_CLIENT 16
#define MAX_WAIT 8
#define TLVT_DB_MINMAX 4                /* (sound/tlv.h's SNDRV_CTL_TLVT_DB_MINMAX) */
#define BUFFER_BYTES_MAX (1u << 20)
#define INFO (SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID | SNDRV_PCM_INFO_INTERLEAVED | \
              SNDRV_PCM_INFO_BLOCK_TRANSFER | SNDRV_PCM_INFO_BATCH | SNDRV_PCM_INFO_PAUSE)

enum { W_WRITE, W_READ, W_DRAIN };
struct waiter {
    uint64_t id;                        /* the request, answered later */
    int kind;
    uint64_t arg;                       /* its struct snd_xferi, in the program */
    uint64_t buf;                       /* the program's samples */
    unsigned long frames, done;
};

struct stream {
    int present;
    struct alsa_caps caps;
    uint64_t owner;                     /* the open PCM file (0: none) */
    int state;                          /* SNDRV_PCM_STATE_* */
    int access, format, ch;
    unsigned rate;
    unsigned long period, buffer, boundary;
    unsigned fbytes;                    /* a frame's */
    unsigned long avail_min, start_threshold, stop_threshold;
    unsigned long hw, appl;
    unsigned long delay;                /* the backend's */
    unsigned long tail;                 /* draining: silence taken since the last samples (they are
                                           heard once the backend took its delay's worth after them) */
    int memfd;
    uint8_t *ring;
    size_t ringsz;
    int dev_on;                         /* the backend streaming */
    int stop_pending;                   /* (stopped from the main loop, not inside a transfer's callback) */
    struct timespec trigger;
    struct waiter w[MAX_WAIT];
    int nw;
    uint32_t told;                      /* the events poll shows the owner */
};

struct alsa_card {
    int host, num;
    char id[16], driver[16], name[32], longname[80], mixer[80], comp[128];
    struct stream s[2];
    struct alsa_ctl ctl[ALSA_MAX_CTL];
    int nctl;
    long val[ALSA_MAX_CTL][8];
    const struct alsa_ops *ops;
    void *drv;
};

static struct alsa_card *cards[ALSA_MAX];
static int factory = -1;

int alsa_preopen(void)
{
    if (factory < 0)
        factory = open("/dev/dri-host", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    return factory < 0 ? -1 : 0;
}

int alsa_format_bytes(int f)
{
    switch (f) {
    case SNDRV_PCM_FORMAT_U8:
    case SNDRV_PCM_FORMAT_S8:
        return 1;
    case SNDRV_PCM_FORMAT_S16_LE:
        return 2;
    case SNDRV_PCM_FORMAT_S24_3LE:
        return 3;
    case SNDRV_PCM_FORMAT_S24_LE:
    case SNDRV_PCM_FORMAT_S32_LE:
    case SNDRV_PCM_FORMAT_FLOAT_LE:
        return 4;
    }
    return 0;
}
static int format_bits(int f) { return f == SNDRV_PCM_FORMAT_S24_LE ? 24 : alsa_format_bytes(f) * 8; }

/* ---- intervals and masks (the kernel's arithmetic) ---- */

typedef struct snd_interval iv_t;
static iv_t *ivp(struct snd_pcm_hw_params *p, int k) { return &p->intervals[k - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL]; }
static struct snd_mask *mkp(struct snd_pcm_hw_params *p, int k) { return &p->masks[k - SNDRV_PCM_HW_PARAM_FIRST_MASK]; }

static unsigned div32(unsigned a, unsigned b, unsigned *r)
{
    if (!b) {
        *r = 0;
        return UINT_MAX;
    }
    *r = a % b;
    return a / b;
}
static unsigned mul32(unsigned a, unsigned b)
{
    if (!b)
        return 0;
    if (UINT_MAX / b < a)
        return UINT_MAX;
    return a * b;
}
static unsigned muldiv32(unsigned a, unsigned b, unsigned c, unsigned *r)
{
    uint64_t n = (uint64_t)a * b;
    if (!c) {
        *r = 0;
        return UINT_MAX;
    }
    *r = (unsigned)(n % c);
    n /= c;
    if (n >= UINT_MAX) {
        *r = 0;
        return UINT_MAX;
    }
    return (unsigned)n;
}
static void iv_none(iv_t *i) { i->empty = 1; }
static int iv_checkempty(const iv_t *i)
{
    return i->min > i->max || (i->min == i->max && (i->openmin || i->openmax));
}
static int iv_single(const iv_t *i)
{
    return i->min == i->max || (i->min + 1 == i->max && (i->openmin || i->openmax));
}
static unsigned iv_value(const iv_t *i) { return i->openmin && !i->openmax ? i->max : i->min; }

/* i narrowed to v: 1 changed, 0 not, -EINVAL empty */
static int iv_refine(iv_t *i, const iv_t *v)
{
    int changed = 0;
    if (i->empty)
        return -EINVAL;
    if (i->min < v->min) {
        i->min = v->min;
        i->openmin = v->openmin;
        changed = 1;
    } else if (i->min == v->min && !i->openmin && v->openmin) {
        i->openmin = 1;
        changed = 1;
    }
    if (i->max > v->max) {
        i->max = v->max;
        i->openmax = v->openmax;
        changed = 1;
    } else if (i->max == v->max && !i->openmax && v->openmax) {
        i->openmax = 1;
        changed = 1;
    }
    if (!i->integer && v->integer) {
        i->integer = 1;
        changed = 1;
    }
    if (i->integer) {
        if (i->openmin) {
            i->min++;
            i->openmin = 0;
        }
        if (i->openmax) {
            i->max--;
            i->openmax = 0;
        }
    } else if (!i->openmin && !i->openmax && i->min == i->max)
        i->integer = 1;
    if (iv_checkempty(i)) {
        iv_none(i);
        return -EINVAL;
    }
    return changed;
}
static int iv_refine_range(iv_t *i, unsigned min, unsigned max, int integer)
{
    iv_t v = { 0 };
    v.min = min;
    v.max = max;
    v.integer = (unsigned)integer;
    return iv_refine(i, &v);
}
static void iv_mul(const iv_t *a, const iv_t *b, iv_t *c)
{
    if (a->empty || b->empty) {
        iv_none(c);
        return;
    }
    c->empty = 0;
    c->min = mul32(a->min, b->min);
    c->openmin = a->openmin || b->openmin;
    c->max = mul32(a->max, b->max);
    c->openmax = a->openmax || b->openmax;
    c->integer = a->integer && b->integer;
}
static void iv_div(const iv_t *a, const iv_t *b, iv_t *c)
{
    unsigned r;
    if (a->empty || b->empty) {
        iv_none(c);
        return;
    }
    c->empty = 0;
    c->min = div32(a->min, b->max, &r);
    c->openmin = r || a->openmin || b->openmax;
    if (b->min > 0) {
        c->max = div32(a->max, b->min, &r);
        if (r) {
            c->max++;
            c->openmax = 1;
        } else
            c->openmax = a->openmax || b->openmin;
    } else {
        c->max = UINT_MAX;
        c->openmax = 0;
    }
    c->integer = 0;
}
/* c = a * b / k */
static void iv_muldivk(const iv_t *a, const iv_t *b, unsigned k, iv_t *c)
{
    unsigned r;
    if (a->empty || b->empty) {
        iv_none(c);
        return;
    }
    c->empty = 0;
    c->min = muldiv32(a->min, b->min, k, &r);
    c->openmin = r || a->openmin || b->openmin;
    c->max = muldiv32(a->max, b->max, k, &r);
    if (r) {
        c->max++;
        c->openmax = 1;
    } else
        c->openmax = a->openmax || b->openmax;
    c->integer = 0;
}
/* c = a * k / b */
static void iv_mulkdiv(const iv_t *a, unsigned k, const iv_t *b, iv_t *c)
{
    unsigned r;
    if (a->empty || b->empty) {
        iv_none(c);
        return;
    }
    c->empty = 0;
    c->min = muldiv32(a->min, k, b->max, &r);
    c->openmin = r || a->openmin || b->openmax;
    if (b->min > 0) {
        c->max = muldiv32(a->max, k, b->min, &r);
        if (r) {
            c->max++;
            c->openmax = 1;
        } else
            c->openmax = a->openmax || b->openmin;
    } else {
        c->max = UINT_MAX;
        c->openmax = 0;
    }
    c->integer = 0;
}
static int iv_has(const iv_t *i, unsigned v)
{
    return (v > i->min || (v == i->min && !i->openmin)) && (v < i->max || (v == i->max && !i->openmax));
}

static int mask_test(const struct snd_mask *m, unsigned b) { return b < 256 && (m->bits[b / 32] >> (b % 32)) & 1; }
static int mask_empty(const struct snd_mask *m)
{
    for (int i = 0; i < 8; i++)
        if (m->bits[i])
            return 0;
    return 1;
}
static int mask_first(const struct snd_mask *m)
{
    for (unsigned b = 0; b < 256; b++)
        if (mask_test(m, b))
            return (int)b;
    return -1;
}
/* m &= allowed (bits 0..63): 1 changed, -EINVAL empty */
static int mask_refine(struct snd_mask *m, uint64_t allowed)
{
    struct snd_mask o = *m;
    m->bits[0] &= (uint32_t)allowed;
    m->bits[1] &= (uint32_t)(allowed >> 32);
    for (int i = 2; i < 8; i++)
        m->bits[i] = 0;
    if (mask_empty(m))
        return -EINVAL;
    return memcmp(&o, m, sizeof o) != 0;
}
static uint64_t mask_bits(const struct snd_mask *m) { return m->bits[0] | (uint64_t)m->bits[1] << 32; }

enum { R_MUL, R_DIV, R_MULDIVK, R_MULKDIV };
static const struct { int var, op, a, b; unsigned k; } rules[] = {
    { SNDRV_PCM_HW_PARAM_SAMPLE_BITS, R_DIV, SNDRV_PCM_HW_PARAM_FRAME_BITS, SNDRV_PCM_HW_PARAM_CHANNELS, 0 },
    { SNDRV_PCM_HW_PARAM_FRAME_BITS, R_MUL, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, SNDRV_PCM_HW_PARAM_CHANNELS, 0 },
    { SNDRV_PCM_HW_PARAM_FRAME_BITS, R_MULKDIV, SNDRV_PCM_HW_PARAM_PERIOD_BYTES, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 8 },
    { SNDRV_PCM_HW_PARAM_FRAME_BITS, R_MULKDIV, SNDRV_PCM_HW_PARAM_BUFFER_BYTES, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, 8 },
    { SNDRV_PCM_HW_PARAM_CHANNELS, R_DIV, SNDRV_PCM_HW_PARAM_FRAME_BITS, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 0 },
    { SNDRV_PCM_HW_PARAM_RATE, R_MULKDIV, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, SNDRV_PCM_HW_PARAM_PERIOD_TIME, 1000000 },
    { SNDRV_PCM_HW_PARAM_RATE, R_MULKDIV, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, SNDRV_PCM_HW_PARAM_BUFFER_TIME, 1000000 },
    { SNDRV_PCM_HW_PARAM_PERIODS, R_DIV, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 0 },
    { SNDRV_PCM_HW_PARAM_PERIOD_SIZE, R_DIV, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, SNDRV_PCM_HW_PARAM_PERIODS, 0 },
    { SNDRV_PCM_HW_PARAM_PERIOD_SIZE, R_MULKDIV, SNDRV_PCM_HW_PARAM_PERIOD_BYTES, SNDRV_PCM_HW_PARAM_FRAME_BITS, 8 },
    { SNDRV_PCM_HW_PARAM_PERIOD_SIZE, R_MULDIVK, SNDRV_PCM_HW_PARAM_PERIOD_TIME, SNDRV_PCM_HW_PARAM_RATE, 1000000 },
    { SNDRV_PCM_HW_PARAM_BUFFER_SIZE, R_MUL, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, SNDRV_PCM_HW_PARAM_PERIODS, 0 },
    { SNDRV_PCM_HW_PARAM_BUFFER_SIZE, R_MULKDIV, SNDRV_PCM_HW_PARAM_BUFFER_BYTES, SNDRV_PCM_HW_PARAM_FRAME_BITS, 8 },
    { SNDRV_PCM_HW_PARAM_BUFFER_SIZE, R_MULDIVK, SNDRV_PCM_HW_PARAM_BUFFER_TIME, SNDRV_PCM_HW_PARAM_RATE, 1000000 },
    { SNDRV_PCM_HW_PARAM_PERIOD_BYTES, R_MULDIVK, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, SNDRV_PCM_HW_PARAM_FRAME_BITS, 8 },
    { SNDRV_PCM_HW_PARAM_BUFFER_BYTES, R_MULDIVK, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, SNDRV_PCM_HW_PARAM_FRAME_BITS, 8 },
    { SNDRV_PCM_HW_PARAM_PERIOD_TIME, R_MULKDIV, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, SNDRV_PCM_HW_PARAM_RATE, 1000000 },
    { SNDRV_PCM_HW_PARAM_BUFFER_TIME, R_MULKDIV, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, SNDRV_PCM_HW_PARAM_RATE, 1000000 },
};

/* the rate snapped to the ones the stream takes */
static int rate_list(iv_t *r, const struct alsa_caps *k)
{
    unsigned lo = UINT_MAX, hi = 0;
    for (int i = 0; i < k->nrates; i++)
        if (iv_has(r, k->rates[i])) {
            lo = k->rates[i] < lo ? k->rates[i] : lo;
            hi = k->rates[i] > hi ? k->rates[i] : hi;
        }
    if (lo > hi) {
        iv_none(r);
        return -EINVAL;
    }
    return iv_refine_range(r, lo, hi, 1);
}

/* everything params allows narrowed to what the stream takes and the
   rules: 0, or -EINVAL (nothing left) */
static int refine(struct stream *s, struct snd_pcm_hw_params *p)
{
    struct snd_pcm_hw_params o = *p;
    const struct alsa_caps *k = &s->caps;
    uint64_t access = 1ull << SNDRV_PCM_ACCESS_MMAP_INTERLEAVED | 1ull << SNDRV_PCM_ACCESS_RW_INTERLEAVED;
    if (mask_refine(mkp(p, SNDRV_PCM_HW_PARAM_ACCESS), access) < 0 ||
        mask_refine(mkp(p, SNDRV_PCM_HW_PARAM_FORMAT), k->formats) < 0 ||
        mask_refine(mkp(p, SNDRV_PCM_HW_PARAM_SUBFORMAT), 1ull << SNDRV_PCM_SUBFORMAT_STD) < 0)
        return -EINVAL;
    unsigned rmin = UINT_MAX, rmax = 0;
    for (int i = 0; i < k->nrates; i++) {
        rmin = k->rates[i] < rmin ? k->rates[i] : rmin;
        rmax = k->rates[i] > rmax ? k->rates[i] : rmax;
    }
    if (iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_CHANNELS), k->ch_min, k->ch_max, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_RATE), rmin, rmax, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_SAMPLE_BITS), 0, UINT_MAX, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_FRAME_BITS), 0, UINT_MAX, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE), 0, UINT_MAX, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE), 0, UINT_MAX, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_PERIOD_BYTES), 64, BUFFER_BYTES_MAX / 2, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_PERIODS), 2, 1024, 1) < 0 ||
        iv_refine_range(ivp(p, SNDRV_PCM_HW_PARAM_BUFFER_BYTES), 128, BUFFER_BYTES_MAX, 1) < 0)
        return -EINVAL;
    for (int round = 0;; round++) {
        int changed = 0, r;
        /* formats by their width, the width by the formats */
        struct snd_mask *fm = mkp(p, SNDRV_PCM_HW_PARAM_FORMAT);
        iv_t *sb = ivp(p, SNDRV_PCM_HW_PARAM_SAMPLE_BITS);
        uint64_t keep = 0;
        unsigned wmin = UINT_MAX, wmax = 0;
        for (int f = 0; f < 64; f++)
            if (mask_test(fm, (unsigned)f) && alsa_format_bytes(f) && iv_has(sb, (unsigned)alsa_format_bytes(f) * 8)) {
                keep |= 1ull << f;
                unsigned w = (unsigned)alsa_format_bytes(f) * 8;
                wmin = w < wmin ? w : wmin;
                wmax = w > wmax ? w : wmax;
            }
        if ((r = mask_refine(fm, keep)) < 0 || iv_refine_range(sb, wmin, wmax, 1) < 0)
            return -EINVAL;
        changed |= r;
        if ((r = rate_list(ivp(p, SNDRV_PCM_HW_PARAM_RATE), k)) < 0)
            return -EINVAL;
        changed |= r;
        for (unsigned i = 0; i < sizeof rules / sizeof rules[0]; i++) {
            iv_t t = { 0 };
            const iv_t *a = ivp(p, rules[i].a), *b = ivp(p, rules[i].b);
            switch (rules[i].op) {
            case R_MUL: iv_mul(a, b, &t); break;
            case R_DIV: iv_div(a, b, &t); break;
            case R_MULDIVK: iv_muldivk(a, b, rules[i].k, &t); break;
            default: iv_mulkdiv(a, rules[i].k, b, &t); break;
            }
            if (t.empty || (r = iv_refine(ivp(p, rules[i].var), &t)) < 0)
                return -EINVAL;
            changed |= r;
        }
        if (!changed || round > 100)
            break;
    }
    p->cmask = 0;
    for (int i = SNDRV_PCM_HW_PARAM_FIRST_MASK; i <= SNDRV_PCM_HW_PARAM_LAST_MASK; i++)
        if (memcmp(mkp(p, i), mkp(&o, i), sizeof(struct snd_mask)))
            p->cmask |= 1u << i;
    for (int i = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; i++)
        if (memcmp(ivp(p, i), ivp(&o, i), sizeof(iv_t)))
            p->cmask |= 1u << i;
    p->info = INFO;
    p->fifo_size = 0;
    struct snd_mask *fm = mkp(p, SNDRV_PCM_HW_PARAM_FORMAT);
    int f = mask_first(fm);
    if (!p->msbits && f >= 0 && mask_bits(fm) == 1ull << f)
        p->msbits = (unsigned)format_bits(f);
    iv_t *rt = ivp(p, SNDRV_PCM_HW_PARAM_RATE);
    if (!p->rate_den && iv_single(rt)) {
        p->rate_num = iv_value(rt);
        p->rate_den = 1;
    }
    return 0;
}

/* one setting chosen for what is still open (the kernel's order) */
static int choose(struct stream *s, struct snd_pcm_hw_params *p)
{
    static const int vars[] = { SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_HW_PARAM_SUBFORMAT,
                                SNDRV_PCM_HW_PARAM_CHANNELS, SNDRV_PCM_HW_PARAM_RATE, SNDRV_PCM_HW_PARAM_PERIOD_TIME,
                                SNDRV_PCM_HW_PARAM_BUFFER_SIZE };
    for (unsigned v = 0; v < sizeof vars / sizeof vars[0]; v++) {
        int k = vars[v];
        if (k <= SNDRV_PCM_HW_PARAM_LAST_MASK) {
            struct snd_mask *m = mkp(p, k);
            int b = mask_first(m);
            if (b < 0)
                return -EINVAL;
            memset(m, 0, sizeof *m);
            m->bits[b / 32] = 1u << (b % 32);
        } else {
            iv_t *i = ivp(p, k);
            if (iv_single(i))
                continue;
            if (k == SNDRV_PCM_HW_PARAM_BUFFER_SIZE) {      /* (the largest buffer) */
                i->min = i->max;
                if (i->openmax)
                    i->min--;
                i->openmin = 0;
            } else {
                i->max = i->min;
                if (i->openmin)
                    i->max++;
                i->openmax = 0;
            }
        }
        if (refine(s, p) < 0)
            return -EINVAL;
    }
    return 0;
}

/* ---- positions ---- */

static long avail(const struct stream *s, int st)
{
    long a = st == ALSA_PLAY ? (long)s->hw + (long)s->buffer - (long)s->appl : (long)s->hw - (long)s->appl;
    if (a < 0)
        a += (long)s->boundary;
    else if ((unsigned long)a >= s->boundary)
        a -= (long)s->boundary;
    return a;
}
static long hw_avail(const struct stream *s, int st) { return (long)s->buffer - avail(s, st); }
static unsigned long fwd(const struct stream *s, unsigned long p, unsigned long n)
{
    p += n;
    return p >= s->boundary ? p - s->boundary : p;
}
static unsigned long back(const struct stream *s, unsigned long p, unsigned long n)
{
    return p >= n ? p - n : p + s->boundary - n;
}

static void now(struct timespec *t) { clock_gettime(CLOCK_MONOTONIC, t); }

/* ---- answering ---- */

static void reply(struct alsa_card *c, uint64_t id, long result, const void *data, uint32_t size)
{
    static char out[sizeof(struct drihost_reply) + 2048];
    struct drihost_reply r = { id, result, size, 0 };
    if (size > 2048)
        size = r.size = 0;
    memcpy(out, &r, sizeof r);
    if (size)
        memcpy(out + sizeof r, data, size);
    if (write(c->host, out, sizeof r + size) < 0 && errno != ENOENT)
        fprintf(stderr, "alsa: card %d: a reply: %s\n", c->num, strerror(errno));
}

/* the program's memory, while its request id is open: 0, or -1 */
static int access_client(struct alsa_card *c, uint64_t id, uint64_t addr, void *buf, size_t len, int towards)
{
    struct drihost_access a = { id, addr, (uint64_t)(uintptr_t)buf, len, (uint32_t)towards, 0 };
    return len ? (int)ioctl(c->host, DRIHOST_ACCESS, &a) : 0;
}

static void tell(struct alsa_card *c, int st)
{
    struct stream *s = &c->s[st];
    if (!s->owner)
        return;
    uint32_t ev = 0, ok = st == ALSA_PLAY ? POLLOUT : POLLIN;
    switch (s->state) {
    case SNDRV_PCM_STATE_RUNNING:
    case SNDRV_PCM_STATE_PREPARED:
    case SNDRV_PCM_STATE_PAUSED:
        if ((unsigned long)avail(s, st) >= s->avail_min)
            ev = ok;
        break;
    case SNDRV_PCM_STATE_DRAINING:
        if (st == ALSA_CAPT)
            ev = avail(s, st) > 0 ? POLLIN : POLLIN | POLLERR;
        break;
    default:
        ev = ok | POLLERR;
    }
    if (ev == s->told)
        return;
    struct drihost_ready rd = { s->owner, ev, 0 };
    ioctl(c->host, DRIHOST_READY, &rd);
    s->told = ev;
}

/* ---- the stream ---- */

static int dev_start(struct alsa_card *c, int st)
{
    struct stream *s = &c->s[st];
    if (s->stop_pending) {              /* (a drain's end not stopped yet: it goes on) */
        s->stop_pending = 0;
        return 0;
    }
    if (s->dev_on)
        return 0;
    int r = c->ops->start(c->drv, st, s->rate, (unsigned)s->ch, s->format);
    if (r == 0)
        s->dev_on = 1;
    return r;
}
static void dev_stop(struct alsa_card *c, int st)
{
    struct stream *s = &c->s[st];
    s->stop_pending = 0;
    if (s->dev_on)
        c->ops->stop(c->drv, st);
    s->dev_on = 0;
    s->delay = 0;
}

static int start(struct alsa_card *c, int st)
{
    struct stream *s = &c->s[st];
    if (s->state != SNDRV_PCM_STATE_PREPARED)
        return -EBADFD;
    if (st == ALSA_PLAY && hw_avail(s, st) <= 0)
        return -EPIPE;
    s->state = SNDRV_PCM_STATE_RUNNING;  /* (first: the backend's first transfers take samples already) */
    now(&s->trigger);
    int r = dev_start(c, st);
    if (r < 0)
        s->state = SNDRV_PCM_STATE_PREPARED;
    return r;
}

static void xrun(struct alsa_card *c, int st)
{
    c->s[st].state = SNDRV_PCM_STATE_XRUN;
    now(&c->s[st].trigger);
}

/* frames between the ring and the program's memory (request id open) */
static long move(struct alsa_card *c, int st, uint64_t id, uint64_t buf, unsigned long n)
{
    struct stream *s = &c->s[st];
    unsigned long pos = s->appl % s->buffer;
    unsigned long first = n < s->buffer - pos ? n : s->buffer - pos;
    int towards = st == ALSA_CAPT;      /* capture: ring to the program */
    if (access_client(c, id, buf, s->ring + pos * s->fbytes, first * s->fbytes, towards) < 0 ||
        access_client(c, id, buf + first * s->fbytes, s->ring, (n - first) * s->fbytes, towards) < 0)
        return -EFAULT;
    s->appl = fwd(s, s->appl, n);
    return (long)n;
}

static void finish_xfer(struct alsa_card *c, struct waiter *w, long result)
{
    if (result >= 0) {
        int64_t r = (int64_t)result;
        if (access_client(c, w->id, w->arg, &r, sizeof r, 1) < 0)
            result = -EFAULT;
        else
            result = 0;
    }
    reply(c, w->id, result, 0, 0);
}

/* a transfer's next part: 1 done (answered), 0 not yet */
static int xfer_step(struct alsa_card *c, int st, struct waiter *w, int nonblock)
{
    struct stream *s = &c->s[st];
    for (;;) {
        switch (s->state) {
        case SNDRV_PCM_STATE_XRUN:
            finish_xfer(c, w, w->done ? (long)w->done : -EPIPE);
            return 1;
        case SNDRV_PCM_STATE_PREPARED:
        case SNDRV_PCM_STATE_RUNNING:
        case SNDRV_PCM_STATE_PAUSED:
            break;
        case SNDRV_PCM_STATE_DRAINING:
            if (st == ALSA_CAPT)
                break;
            /* fall through */
        default:
            finish_xfer(c, w, w->done ? (long)w->done : -EBADFD);
            return 1;
        }
        if (st == ALSA_CAPT && s->state == SNDRV_PCM_STATE_PREPARED &&
            w->frames - w->done >= s->start_threshold && start(c, st) < 0) {
            finish_xfer(c, w, -EIO);
            return 1;
        }
        long a = avail(s, st);
        if (a > (long)s->buffer)
            a = (long)s->buffer;
        unsigned long k = w->frames - w->done < (unsigned long)a ? w->frames - w->done : (unsigned long)a;
        if (k) {
            long r = move(c, st, w->id, w->buf + w->done * s->fbytes, k);
            if (r < 0) {
                finish_xfer(c, w, w->done ? (long)w->done : r);
                return 1;
            }
            w->done += k;
            if (st == ALSA_PLAY && s->state == SNDRV_PCM_STATE_PREPARED &&
                (unsigned long)hw_avail(s, st) >= s->start_threshold && start(c, st) < 0) {
                finish_xfer(c, w, -EIO);
                return 1;
            }
        }
        if (w->done == w->frames) {
            finish_xfer(c, w, (long)w->done);
            return 1;
        }
        if (s->state == SNDRV_PCM_STATE_DRAINING && st == ALSA_CAPT && !avail(s, st)) {
            finish_xfer(c, w, (long)w->done);
            return 1;
        }
        if (!k) {
            if (nonblock) {
                finish_xfer(c, w, w->done ? (long)w->done : -EAGAIN);
                return 1;
            }
            return 0;
        }
    }
}

/* waiters whose time came; then poll's events */
static void service(struct alsa_card *c, int st)
{
    struct stream *s = &c->s[st];
    for (int i = 0; i < s->nw;) {
        struct waiter *w = &s->w[i];
        int done;
        if (w->kind == W_DRAIN) {
            done = s->state != SNDRV_PCM_STATE_DRAINING;
            if (done)
                reply(c, w->id, 0, 0, 0);
        } else
            done = xfer_step(c, st, w, 0);
        if (done)
            *w = s->w[--s->nw];
        else
            i++;
    }
    tell(c, st);
}

static void fail_waiters(struct alsa_card *c, int st, long err)
{
    struct stream *s = &c->s[st];
    for (int i = 0; i < s->nw; i++) {
        struct waiter *w = &s->w[i];
        if (w->kind == W_DRAIN)
            reply(c, w->id, err, 0, 0);
        else
            finish_xfer(c, w, w->done ? (long)w->done : err);
    }
    s->nw = 0;
}

static void free_ring(struct stream *s)
{
    if (s->ring)
        munmap(s->ring, s->ringsz);
    if (s->memfd >= 0)
        close(s->memfd);
    s->ring = 0;
    s->memfd = -1;
    s->ringsz = 0;
}

static void silence(struct stream *s, uint8_t *p, unsigned long frames)
{
    memset(p, s->format == SNDRV_PCM_FORMAT_U8 ? 0x80 : 0, frames * s->fbytes);
}

void alsa_pull(struct alsa_card *c, void *buf, unsigned n)
{
    struct stream *s = &c->s[ALSA_PLAY];
    uint8_t *o = buf;
    if (!s->ring)
        return;
    unsigned long real = 0;
    if (s->state == SNDRV_PCM_STATE_RUNNING || s->state == SNDRV_PCM_STATE_DRAINING) {
        long have = hw_avail(s, ALSA_PLAY);
        real = have <= 0 ? 0 : (unsigned long)have < n ? (unsigned long)have : n;
        unsigned long pos = s->hw % s->buffer;
        unsigned long first = real < s->buffer - pos ? real : s->buffer - pos;
        memcpy(o, s->ring + pos * s->fbytes, first * s->fbytes);
        memcpy(o + first * s->fbytes, s->ring, (real - first) * s->fbytes);
        s->hw = fwd(s, s->hw, real);
        if (s->state == SNDRV_PCM_STATE_DRAINING) {
            if (hw_avail(s, ALSA_PLAY) <= 0) {
                s->tail += n - real;
                if (s->tail >= s->delay) {  /* (the backend's queue played out: stopping loses nothing) */
                    s->state = SNDRV_PCM_STATE_SETUP;
                    s->stop_pending = 1;
                }
            }
        } else {
            if (real < n && s->stop_threshold >= s->boundary)
                s->hw = fwd(s, s->hw, n - real);    /* (never stopped: the clock goes on, silence heard) */
            if ((unsigned long)avail(s, ALSA_PLAY) >= s->stop_threshold) {
                xrun(c, ALSA_PLAY);
                s->stop_pending = 1;
            }
        }
    }
    silence(s, o + real * s->fbytes, n - real);
    service(c, ALSA_PLAY);
}

void alsa_push(struct alsa_card *c, const void *buf, unsigned n)
{
    struct stream *s = &c->s[ALSA_CAPT];
    const uint8_t *in = buf;
    if (!s->ring || s->state != SNDRV_PCM_STATE_RUNNING)
        return;
    while (n) {
        unsigned long pos = s->hw % s->buffer;
        unsigned long k = n < s->buffer - pos ? n : s->buffer - pos;
        memcpy(s->ring + pos * s->fbytes, in, k * s->fbytes);
        in += k * s->fbytes;
        n -= (unsigned)k;
        s->hw = fwd(s, s->hw, k);
    }
    if ((unsigned long)avail(s, ALSA_CAPT) >= s->stop_threshold) {
        xrun(c, ALSA_CAPT);
        s->stop_pending = 1;
    }
    service(c, ALSA_CAPT);
}

void alsa_set_delay(struct alsa_card *c, int st, unsigned frames) { c->s[st].delay = frames; }

/* ---- the PCM's requests ---- */

static void fill_info(struct alsa_card *c, int st, struct snd_pcm_info *i)
{
    memset(i, 0, sizeof *i);
    i->device = 0;
    i->subdevice = 0;
    i->stream = st;
    i->card = c->num;
    snprintf((char *)i->id, sizeof i->id, "USB Audio");
    snprintf((char *)i->name, sizeof i->name, "%.63s", c->name);
    snprintf((char *)i->subname, sizeof i->subname, "subdevice #0");
    i->dev_class = SNDRV_PCM_CLASS_GENERIC;
    i->subdevices_count = 1;
    i->subdevices_avail = c->s[st].owner ? 0 : 1;
}

static void fill_status(struct alsa_card *c, int st, struct snd_pcm_status *x)
{
    struct stream *s = &c->s[st];
    memset(x, 0, sizeof *x);
    x->state = s->state;
    x->trigger_tstamp = s->trigger;
    now(&x->tstamp);
    x->appl_ptr = s->appl;
    x->hw_ptr = s->hw;
    long a = avail(s, st);
    x->avail = (snd_pcm_uframes_t)a;
    x->avail_max = (snd_pcm_uframes_t)a;
    x->delay = st == ALSA_PLAY ? hw_avail(s, st) + (long)s->delay : a + (long)s->delay;
    x->suspended_state = SNDRV_PCM_STATE_OPEN;
}

static int hw_params(struct alsa_card *c, int st, struct snd_pcm_hw_params *p)
{
    struct stream *s = &c->s[st];
    if (s->state != SNDRV_PCM_STATE_OPEN && s->state != SNDRV_PCM_STATE_SETUP && s->state != SNDRV_PCM_STATE_PREPARED)
        return -EBADFD;
    if (refine(s, p) < 0 || choose(s, p) < 0)
        return -EINVAL;
    dev_stop(c, st);
    free_ring(s);
    s->access = mask_first(mkp(p, SNDRV_PCM_HW_PARAM_ACCESS));
    s->format = mask_first(mkp(p, SNDRV_PCM_HW_PARAM_FORMAT));
    s->ch = (int)iv_value(ivp(p, SNDRV_PCM_HW_PARAM_CHANNELS));
    s->rate = iv_value(ivp(p, SNDRV_PCM_HW_PARAM_RATE));
    s->period = iv_value(ivp(p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE));
    s->buffer = iv_value(ivp(p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE));
    s->fbytes = (unsigned)(alsa_format_bytes(s->format) * s->ch);
    if (!s->buffer || !s->period || !s->fbytes) {
        s->state = SNDRV_PCM_STATE_OPEN;
        return -EINVAL;
    }
    s->boundary = s->buffer;
    while (s->boundary * 2 <= (unsigned long)LONG_MAX - s->buffer)
        s->boundary *= 2;
    s->ringsz = (s->buffer * s->fbytes + 4095) & ~(size_t)4095;
    s->memfd = (int)syscall(SYS_memfd_create, "alsa-pcm", MFD_CLOEXEC);
    if (s->memfd < 0 || ftruncate(s->memfd, (off_t)s->ringsz) < 0 ||
        (s->ring = mmap(0, s->ringsz, PROT_READ | PROT_WRITE, MAP_SHARED, s->memfd, 0)) == MAP_FAILED) {
        s->ring = 0;
        free_ring(s);
        s->state = SNDRV_PCM_STATE_OPEN;
        return -ENOMEM;
    }
    silence(s, s->ring, s->buffer);
    s->avail_min = s->period;
    s->start_threshold = 1;
    s->stop_threshold = s->buffer;
    s->hw = s->appl = 0;
    s->state = SNDRV_PCM_STATE_SETUP;
    p->rmask = 0;
    return 0;
}

static void hw_free(struct alsa_card *c, int st)
{
    struct stream *s = &c->s[st];
    fail_waiters(c, st, -EBADFD);
    dev_stop(c, st);
    free_ring(s);
    s->state = SNDRV_PCM_STATE_OPEN;
}

static int drop(struct alsa_card *c, int st)
{
    struct stream *s = &c->s[st];
    if (s->state == SNDRV_PCM_STATE_OPEN)
        return -EBADFD;
    dev_stop(c, st);
    if (s->state != SNDRV_PCM_STATE_SETUP) {
        s->state = SNDRV_PCM_STATE_SETUP;
        now(&s->trigger);
    }
    fail_waiters(c, st, -EBADFD);
    return 0;
}

static long pcm_ioctl(struct alsa_card *c, int st, const struct drihost_req *q, void *a, int nonblock, int *deferred)
{
    struct stream *s = &c->s[st];
    switch (q->cmd) {
    case SNDRV_PCM_IOCTL_PVERSION:
        *(int *)a = SNDRV_PCM_VERSION;
        return 0;
    case SNDRV_PCM_IOCTL_INFO:
        fill_info(c, st, a);
        return 0;
    case SNDRV_PCM_IOCTL_TSTAMP:
    case SNDRV_PCM_IOCTL_TTSTAMP:
    case SNDRV_PCM_IOCTL_USER_PVERSION:
        return 0;
    case SNDRV_PCM_IOCTL_HW_REFINE:
        return refine(s, a);
    case SNDRV_PCM_IOCTL_HW_PARAMS:
        return hw_params(c, st, a);
    case SNDRV_PCM_IOCTL_HW_FREE:
        if (s->state != SNDRV_PCM_STATE_SETUP && s->state != SNDRV_PCM_STATE_PREPARED &&
            s->state != SNDRV_PCM_STATE_OPEN && s->state != SNDRV_PCM_STATE_XRUN)
            return -EBADFD;
        hw_free(c, st);
        return 0;
    case SNDRV_PCM_IOCTL_SW_PARAMS: {
        struct snd_pcm_sw_params *p = a;
        if (s->state == SNDRV_PCM_STATE_OPEN)
            return -EBADFD;
        if (p->avail_min == 0 || p->tstamp_mode > SNDRV_PCM_TSTAMP_LAST)
            return -EINVAL;
        s->avail_min = p->avail_min;
        s->start_threshold = p->start_threshold;
        s->stop_threshold = p->stop_threshold;
        p->boundary = s->boundary;
        tell(c, st);
        return 0;
    }
    case SNDRV_PCM_IOCTL_STATUS:
    case SNDRV_PCM_IOCTL_STATUS_EXT:
        fill_status(c, st, a);
        return 0;
    case SNDRV_PCM_IOCTL_DELAY: {
        if (s->state != SNDRV_PCM_STATE_RUNNING && s->state != SNDRV_PCM_STATE_DRAINING &&
            s->state != SNDRV_PCM_STATE_PREPARED && s->state != SNDRV_PCM_STATE_PAUSED)
            return s->state == SNDRV_PCM_STATE_XRUN ? -EPIPE : -EBADFD;
        struct snd_pcm_status x;
        fill_status(c, st, &x);
        *(snd_pcm_sframes_t *)a = x.delay;
        return 0;
    }
    case SNDRV_PCM_IOCTL_HWSYNC:
        return s->state == SNDRV_PCM_STATE_XRUN ? -EPIPE : 0;
    case SNDRV_PCM_IOCTL_SYNC_PTR: {
        struct snd_pcm_sync_ptr *p = a;  /* (also before the parameters: alsa-lib asks right after opening) */
        if (!(p->flags & SNDRV_PCM_SYNC_PTR_APPL) && s->boundary) {
            if (p->c.control.appl_ptr >= s->boundary)
                return -EINVAL;
            s->appl = p->c.control.appl_ptr;
        }
        if (!(p->flags & SNDRV_PCM_SYNC_PTR_AVAIL_MIN) && p->c.control.avail_min)
            s->avail_min = p->c.control.avail_min;
        memset(&p->s, 0, sizeof p->s);
        p->s.status.state = s->state;
        p->s.status.hw_ptr = s->hw;
        now(&p->s.status.tstamp);
        p->s.status.suspended_state = SNDRV_PCM_STATE_OPEN;
        p->c.control.appl_ptr = s->appl;
        p->c.control.avail_min = s->avail_min;
        service(c, st);
        return 0;
    }
    case SNDRV_PCM_IOCTL_CHANNEL_INFO: {
        struct snd_pcm_channel_info *i = a;
        if (s->state == SNDRV_PCM_STATE_OPEN)
            return -EBADFD;
        if (i->channel >= (unsigned)s->ch)
            return -EINVAL;
        i->offset = 0;
        i->first = i->channel * (unsigned)alsa_format_bytes(s->format) * 8;
        i->step = s->fbytes * 8;
        return 0;
    }
    case SNDRV_PCM_IOCTL_PREPARE:
        if (s->state == SNDRV_PCM_STATE_OPEN)
            return -EBADFD;
        fail_waiters(c, st, -EBADFD);
        dev_stop(c, st);
        s->hw = s->appl = 0;
        s->state = SNDRV_PCM_STATE_PREPARED;
        silence(s, s->ring, s->buffer);
        tell(c, st);
        return 0;
    case SNDRV_PCM_IOCTL_RESET:
        if (s->state == SNDRV_PCM_STATE_OPEN || s->state == SNDRV_PCM_STATE_SETUP)
            return -EBADFD;
        s->appl = s->hw;
        tell(c, st);
        return 0;
    case SNDRV_PCM_IOCTL_START: {
        int r = start(c, st);
        tell(c, st);
        return r;
    }
    case SNDRV_PCM_IOCTL_DROP: {
        int r = drop(c, st);
        tell(c, st);
        return r;
    }
    case SNDRV_PCM_IOCTL_DRAIN:
        switch (s->state) {
        case SNDRV_PCM_STATE_OPEN:
            return -EBADFD;
        case SNDRV_PCM_STATE_SETUP:
            return 0;
        case SNDRV_PCM_STATE_XRUN:
            drop(c, st);
            tell(c, st);
            return 0;
        case SNDRV_PCM_STATE_PREPARED:
            if (st == ALSA_CAPT || hw_avail(s, st) <= 0 || start(c, st) < 0) {
                drop(c, st);
                tell(c, st);
                return 0;
            }
            /* fall through */
        default:
            if (st == ALSA_CAPT) {      /* (what was captured stays readable) */
                dev_stop(c, st);
                s->state = avail(s, st) > 0 ? SNDRV_PCM_STATE_DRAINING : SNDRV_PCM_STATE_SETUP;
                tell(c, st);
                return 0;
            }
            s->state = SNDRV_PCM_STATE_DRAINING;
            s->tail = 0;
            tell(c, st);
            if (nonblock)
                return -EAGAIN;
            if (s->nw == MAX_WAIT)
                return -EBUSY;
            s->w[s->nw++] = (struct waiter){ q->id, W_DRAIN, 0, 0, 0, 0 };
            *deferred = 1;
            return 0;
        }
    case SNDRV_PCM_IOCTL_PAUSE: {
        int push = *(int *)a;
        if (push && s->state == SNDRV_PCM_STATE_RUNNING)
            s->state = SNDRV_PCM_STATE_PAUSED;
        else if (!push && s->state == SNDRV_PCM_STATE_PAUSED)
            s->state = SNDRV_PCM_STATE_RUNNING;
        else
            return -EBADFD;
        now(&s->trigger);
        tell(c, st);
        return 0;
    }
    case SNDRV_PCM_IOCTL_REWIND:
    case SNDRV_PCM_IOCTL_FORWARD: {
        if (s->state == SNDRV_PCM_STATE_OPEN || s->state == SNDRV_PCM_STATE_SETUP)
            return -EBADFD;
        if (s->state == SNDRV_PCM_STATE_XRUN)
            return -EPIPE;
        unsigned long want = *(unsigned long *)a;
        long room = q->cmd == SNDRV_PCM_IOCTL_REWIND ? hw_avail(s, st) : avail(s, st);
        if (room < 0)
            room = 0;
        unsigned long k = want < (unsigned long)room ? want : (unsigned long)room;
        s->appl = q->cmd == SNDRV_PCM_IOCTL_REWIND ? back(s, s->appl, k) : fwd(s, s->appl, k);
        unsigned long r = k;
        if (access_client(c, q->id, q->arg, &r, sizeof r, 1) < 0)
            return -EFAULT;
        tell(c, st);
        return 0;
    }
    case SNDRV_PCM_IOCTL_XRUN:
        if (s->state != SNDRV_PCM_STATE_RUNNING && s->state != SNDRV_PCM_STATE_PREPARED &&
            s->state != SNDRV_PCM_STATE_PAUSED && s->state != SNDRV_PCM_STATE_DRAINING)
            return -EBADFD;
        xrun(c, st);
        dev_stop(c, st);
        service(c, st);
        return 0;
    case SNDRV_PCM_IOCTL_WRITEI_FRAMES:
    case SNDRV_PCM_IOCTL_READI_FRAMES: {
        struct snd_xferi *x = a;
        if ((q->cmd == SNDRV_PCM_IOCTL_WRITEI_FRAMES) != (st == ALSA_PLAY))
            return -EINVAL;
        if (s->state == SNDRV_PCM_STATE_OPEN || s->state == SNDRV_PCM_STATE_SETUP)
            return -EBADFD;
        if (s->state == SNDRV_PCM_STATE_XRUN)
            return -EPIPE;
        if (s->access != SNDRV_PCM_ACCESS_RW_INTERLEAVED)
            return -EINVAL;
        struct waiter w = { q->id, st == ALSA_PLAY ? W_WRITE : W_READ, q->arg, (uint64_t)(uintptr_t)x->buf, x->frames, 0 };
        *deferred = 1;                  /* (answered by xfer_step, now or later) */
        if (xfer_step(c, st, &w, nonblock)) {
            tell(c, st);
            return 0;
        }
        if (s->nw == MAX_WAIT) {
            finish_xfer(c, &w, w.done ? (long)w.done : -EBUSY);
            return 0;
        }
        s->w[s->nw++] = w;
        tell(c, st);
        return 0;
    }
    case SNDRV_PCM_IOCTL_RESUME:
        return -ENOSYS;
    }
    return -ENOTTY;
}

/* ---- the mixer's requests ---- */

static int ctl_find(struct alsa_card *c, const struct snd_ctl_elem_id *id)
{
    if (id->numid)
        return id->numid <= (unsigned)c->nctl ? (int)id->numid - 1 : -1;
    for (int i = 0; i < c->nctl; i++)
        if (id->iface == SNDRV_CTL_ELEM_IFACE_MIXER && id->index == (unsigned)c->ctl[i].index &&
            !strncmp((const char *)id->name, c->ctl[i].name, sizeof id->name))
            return i;
    return -1;
}
static void ctl_id(struct alsa_card *c, int i, struct snd_ctl_elem_id *id)
{
    memset(id, 0, sizeof *id);
    id->numid = (unsigned)i + 1;
    id->iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    snprintf((char *)id->name, sizeof id->name, "%s", c->ctl[i].name);
    id->index = (unsigned)c->ctl[i].index;
}

static long ctl_ioctl(struct alsa_card *c, const struct drihost_req *q, void *a)
{
    switch (q->cmd) {
    case SNDRV_CTL_IOCTL_PVERSION:
        *(int *)a = SNDRV_CTL_VERSION;
        return 0;
    case SNDRV_CTL_IOCTL_CARD_INFO: {
        struct snd_ctl_card_info *i = a;
        memset(i, 0, sizeof *i);
        i->card = c->num;
        snprintf((char *)i->id, sizeof i->id, "%s", c->id);
        snprintf((char *)i->driver, sizeof i->driver, "%s", c->driver);
        snprintf((char *)i->name, sizeof i->name, "%s", c->name);
        snprintf((char *)i->longname, sizeof i->longname, "%s", c->longname);
        snprintf((char *)i->mixername, sizeof i->mixername, "%s", c->mixer);
        snprintf((char *)i->components, sizeof i->components, "%s", c->comp);
        return 0;
    }
    case SNDRV_CTL_IOCTL_ELEM_LIST: {
        struct snd_ctl_elem_list *l = a;
        l->count = (unsigned)c->nctl;
        l->used = 0;
        for (unsigned i = l->offset; i < (unsigned)c->nctl && l->used < l->space; i++, l->used++) {
            struct snd_ctl_elem_id id;
            ctl_id(c, (int)i, &id);
            if (access_client(c, q->id, (uint64_t)(uintptr_t)l->pids + l->used * sizeof id, &id, sizeof id, 1) < 0)
                return -EFAULT;
        }
        return 0;
    }
    case SNDRV_CTL_IOCTL_ELEM_INFO: {
        struct snd_ctl_elem_info *e = a;
        int i = ctl_find(c, &e->id);
        if (i < 0)
            return -ENOENT;
        struct alsa_ctl *k = &c->ctl[i];
        memset(e, 0, sizeof *e);
        ctl_id(c, i, &e->id);
        e->type = k->type;
        e->access = SNDRV_CTL_ELEM_ACCESS_READWRITE | (k->db ? SNDRV_CTL_ELEM_ACCESS_TLV_READ : 0);
        e->count = (unsigned)k->count;
        e->value.integer.min = k->type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ? 0 : k->min;
        e->value.integer.max = k->type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ? 1 : k->max;
        e->value.integer.step = k->type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ? 0 : k->step;
        return 0;
    }
    case SNDRV_CTL_IOCTL_ELEM_READ: {
        struct snd_ctl_elem_value *v = a;
        int i = ctl_find(c, &v->id);
        if (i < 0)
            return -ENOENT;
        ctl_id(c, i, &v->id);
        memset(&v->value, 0, sizeof v->value);
        for (int j = 0; j < c->ctl[i].count; j++)
            v->value.integer.value[j] = c->val[i][j];
        return 0;
    }
    case SNDRV_CTL_IOCTL_ELEM_WRITE: {
        struct snd_ctl_elem_value *v = a;
        int i = ctl_find(c, &v->id);
        if (i < 0)
            return -ENOENT;
        struct alsa_ctl *k = &c->ctl[i];
        long nv[8];
        long lo = k->type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ? 0 : k->min;
        long hi = k->type == SNDRV_CTL_ELEM_TYPE_BOOLEAN ? 1 : k->max;
        for (int j = 0; j < k->count; j++) {
            nv[j] = v->value.integer.value[j];
            if (nv[j] < lo || nv[j] > hi)
                return -EINVAL;
        }
        int r = c->ops->set ? c->ops->set(c->drv, i, nv) : -EPERM;
        if (r < 0)
            return r;
        memcpy(c->val[i], nv, sizeof(long) * (size_t)k->count);
        return 0;
    }
    case SNDRV_CTL_IOCTL_TLV_READ: {
        struct snd_ctl_tlv *t = a;
        if (!t->numid || t->numid > (unsigned)c->nctl || !c->ctl[t->numid - 1].db)
            return -ENXIO;
        struct alsa_ctl *k = &c->ctl[t->numid - 1];
        unsigned tlv[4] = { TLVT_DB_MINMAX, 8, (unsigned)k->db_min, (unsigned)k->db_max };
        if (t->length < sizeof tlv)
            return -ENOMEM;
        if (access_client(c, q->id, q->arg + sizeof *t, tlv, sizeof tlv, 1) < 0)
            return -EFAULT;
        return 0;
    }
    case SNDRV_CTL_IOCTL_ELEM_LOCK:
    case SNDRV_CTL_IOCTL_ELEM_UNLOCK:
    case SNDRV_CTL_IOCTL_PCM_PREFER_SUBDEVICE:
    case SNDRV_CTL_IOCTL_SUBSCRIBE_EVENTS:
        return 0;
    case SNDRV_CTL_IOCTL_POWER_STATE:
        *(int *)a = SNDRV_CTL_POWER_D0;
        return 0;
    case SNDRV_CTL_IOCTL_PCM_NEXT_DEVICE: {
        int *d = a;
        *d = *d < 0 && (c->s[0].present || c->s[1].present) ? 0 : -1;
        return 0;
    }
    case SNDRV_CTL_IOCTL_PCM_INFO: {
        struct snd_pcm_info *i = a;
        int st = i->stream;
        if (i->device != 0 || i->subdevice != 0 || st < 0 || st > 1 || !c->s[st].present)
            return -ENOENT;
        fill_info(c, st, i);
        return 0;
    }
    case SNDRV_CTL_IOCTL_HWDEP_NEXT_DEVICE:
    case SNDRV_CTL_IOCTL_RAWMIDI_NEXT_DEVICE:
    case SNDRV_CTL_IOCTL_UMP_NEXT_DEVICE:
        *(int *)a = -1;
        return 0;
    }
    return -ENOTTY;
}

void alsa_ctl_changed(struct alsa_card *c, int i, const long *v)
{
    if (i >= 0 && i < c->nctl)
        memcpy(c->val[i], v, sizeof(long) * (size_t)c->ctl[i].count);
}

/* ---- serving ---- */

/* declared _IOR, yet Linux reads them from the program too (READI's buffer
   and count, the channel asked about, where to start the next device):
   the kernel copies an _IOR's argument out only, so it is fetched here */
static int reads_ior(uint32_t cmd)
{
    return cmd == SNDRV_PCM_IOCTL_READI_FRAMES || cmd == SNDRV_PCM_IOCTL_READN_FRAMES ||
           cmd == SNDRV_PCM_IOCTL_CHANNEL_INFO || cmd == SNDRV_CTL_IOCTL_PCM_NEXT_DEVICE ||
           cmd == SNDRV_CTL_IOCTL_HWDEP_NEXT_DEVICE || cmd == SNDRV_CTL_IOCTL_RAWMIDI_NEXT_DEVICE;
}

static int node_stream(uint32_t minor)   /* -1: the control node */
{
    return minor % 32 == 16 ? ALSA_PLAY : minor % 32 == 24 ? ALSA_CAPT : -1;
}

static void client_gone(struct alsa_card *c, uint64_t id)
{
    for (int st = 0; st < 2; st++) {
        struct stream *s = &c->s[st];
        if (s->owner != id)
            continue;
        fail_waiters(c, st, -EBADFD);
        dev_stop(c, st);
        free_ring(s);
        s->owner = 0;
        s->state = SNDRV_PCM_STATE_OPEN;
        s->told = 0;
    }
}

void alsa_serve(int fd)
{
    struct alsa_card *c = 0;
    for (int i = 0; i < ALSA_MAX; i++)
        if (cards[i] && cards[i]->host == fd)
            c = cards[i];
    if (!c)
        return;
    static char buf[sizeof(struct drihost_req) + 4096];
    for (int n = 0; n < 64; n++) {
        long got = read(c->host, buf, sizeof buf);
        if (got < (long)sizeof(struct drihost_req))
            return;                     /* (EAGAIN: none left) */
        struct drihost_req q;
        memcpy(&q, buf, sizeof q);
        int st = node_stream(q.minor);
        switch (q.op) {
        case DRIHOST_OPEN:
            if (st >= 0) {
                struct stream *s = &c->s[st];
                if (!s->present) {
                    reply(c, q.id, -ENODEV, 0, 0);
                    break;
                }
                if (s->owner) {
                    reply(c, q.id, -EBUSY, 0, 0);
                    break;
                }
                s->owner = q.client;
                s->state = SNDRV_PCM_STATE_OPEN;
                s->told = 0;
                reply(c, q.id, 0, 0, 0);
                tell(c, st);
            } else
                reply(c, q.id, 0, 0, 0);
            break;
        case DRIHOST_RELEASE:
            client_gone(c, q.client);
            break;
        case DRIHOST_IOCTL: {
            static uint8_t arg[4096];
            uint32_t size = _IOC_SIZE(q.cmd);
            if (size > sizeof arg) {
                reply(c, q.id, -ENOTTY, 0, 0);
                break;
            }
            memset(arg, 0, size);
            memcpy(arg, buf + sizeof q, q.size < size ? q.size : size);
            if (reads_ior(q.cmd) && access_client(c, q.id, q.arg, arg, size, 0) < 0) {
                reply(c, q.id, -EFAULT, 0, 0);
                break;
            }
            int deferred = 0;
            long r;
            if (st < 0)
                r = ctl_ioctl(c, &q, arg);
            else if (c->s[st].owner != q.client)
                r = -EBADFD;
            else
                r = pcm_ioctl(c, st, &q, arg, (q.flags & O_NONBLOCK) != 0, &deferred);
            static int told;            /* (what programs ask that is not here: the first few) */
            if (r == -ENOTTY && told < 16) {   /* (ENOENT is ordinary: mixers ask for elements by name) */
                told++;
                fprintf(stderr, "alsa: card %d: %s ioctl %08x: not known\n", c->num, st < 0 ? "control" : "pcm", q.cmd);
            }
            if (!deferred)
                reply(c, q.id, r, arg, r < 0 || !(_IOC_DIR(q.cmd) & _IOC_READ) ? 0 : size);
            break;
        }
        case DRIHOST_MMAP: {
            struct stream *s = st >= 0 ? &c->s[st] : 0;
            struct drihost_map m = { DRIHOST_MAP_FILE, s ? s->memfd : -1, q.offset, { 0, 0 } };
            /* (the status and control pages: refused, alsa-lib then asks with SYNC_PTR) */
            if (!s || s->owner != q.client || s->memfd < 0 || q.offset != 0 || q.len > s->ringsz)
                reply(c, q.id, -ENXIO, 0, 0);
            else
                reply(c, q.id, 0, &m, sizeof m);
            break;
        }
        case DRIHOST_READ:              /* (no control events yet) */
            reply(c, q.id, -EAGAIN, 0, 0);
            break;
        default:
            reply(c, q.id, -EINVAL, 0, 0);
        }
    }
}

int alsa_fds(struct pollfd *p, int max)
{
    int n = 0;
    for (int i = 0; i < ALSA_MAX; i++) {
        struct alsa_card *c = cards[i];
        if (!c)
            continue;
        for (int st = 0; st < 2; st++)  /* (stops a drain's end or an xrun asked for, here outside the transfers) */
            if (c->s[st].stop_pending) {
                dev_stop(c, st);
                tell(c, st);
            }
        if (n < max) {
            p[n].fd = c->host;
            p[n].events = POLLIN;
            p[n].revents = 0;
            n++;
        }
    }
    return n;
}

struct alsa_card *alsa_card_new(const struct alsa_names *nm, const struct alsa_caps *play, const struct alsa_caps *capt,
                                const struct alsa_ctl *ctls, int nctl, const long *vals, const struct alsa_ops *ops,
                                void *drv)
{
    int slot = 0;
    while (slot < ALSA_MAX && cards[slot])
        slot++;
    if (slot == ALSA_MAX || factory < 0 || nctl > ALSA_MAX_CTL) {
        errno = ENOSPC;
        return 0;
    }
    struct alsa_card *c = calloc(1, sizeof *c);
    if (!c)
        return 0;
    snprintf(c->id, sizeof c->id, "%s", nm->id);
    snprintf(c->driver, sizeof c->driver, "%s", nm->driver);
    snprintf(c->name, sizeof c->name, "%s", nm->name);
    snprintf(c->longname, sizeof c->longname, "%s", nm->longname);
    snprintf(c->mixer, sizeof c->mixer, "%s", nm->mixer);
    snprintf(c->comp, sizeof c->comp, "%s", nm->components);
    for (int st = 0; st < 2; st++) {
        const struct alsa_caps *k = st == ALSA_PLAY ? play : capt;
        c->s[st].memfd = -1;
        if (k && k->formats && k->nrates) {
            c->s[st].present = 1;
            c->s[st].caps = *k;
        }
    }
    for (int i = 0; i < nctl; i++) {
        c->ctl[i] = ctls[i];
        c->ctl[i].index = 0;            /* (a name again: the next index, as Linux's elements) */
        for (int j = 0; j < i; j++)
            if (!strcmp(c->ctl[j].name, c->ctl[i].name))
                c->ctl[i].index++;
        if (c->ctl[i].count > 8)
            c->ctl[i].count = 8;
        for (int j = 0; j < c->ctl[i].count; j++)
            c->val[i][j] = *vals++;
    }
    c->nctl = nctl;
    c->ops = ops;
    c->drv = drv;
    c->host = (int)ioctl(factory, DRIHOST_NEW, O_NONBLOCK | O_CLOEXEC);
    struct drihost_register r = { DRIHOST_KIND_SOUND, DRIHOST_ANY };
    if (c->host >= 0 && nm->usbfd >= 0 && nm->usbif >= 0) {   /* (/sys under the device: failing, devices/virtual) */
        struct drihost_usbdevice ud = { nm->usbfd, (unsigned)nm->usbif };
        ioctl(c->host, DRIHOST_USBDEVICE, &ud);
    }
    long n = c->host < 0 ? -1 : ioctl(c->host, DRIHOST_REGISTER_KIND, &r);
    if (n < 0) {
        int e = errno;
        if (c->host >= 0)
            close(c->host);
        free(c);
        errno = e;
        return 0;
    }
    c->num = (int)n;
    cards[slot] = c;
    return c;
}

int alsa_card_num(struct alsa_card *c) { return c->num; }

void alsa_card_free(struct alsa_card *c)
{
    for (int st = 0; st < 2; st++) {
        c->s[st].dev_on = 0;            /* (the device is gone: no stopping it) */
        fail_waiters(c, st, -ENODEV);
        free_ring(&c->s[st]);
    }
    close(c->host);                     /* (the nodes go; their programs get ENODEV) */
    for (int i = 0; i < ALSA_MAX; i++)
        if (cards[i] == c)
            cards[i] = 0;
    free(c);
}

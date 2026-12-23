/* IP fragments reassembled: IPv4's (RFC 791) and IPv6's (RFC 8200).

   A packet's fragments are kept by family, addresses, identification and
   protocol (and namespace), eight packets at once (a ninth pushes the
   oldest out), 30 s (IPv4) or 60 s (IPv6) from its first fragment, 65535
   bytes of data at most. Fragments that overlap drop the whole packet
   (RFC 5722; Linux does so for both families); an exact repeat is
   ignored. Every fragment but the last is a multiple of 8 bytes long.

   The caller gives a fragment's unfragmentable part (its IP header, with
   the protocol as after reassembly) with the first one; the packet comes
   back whole, that part and then the data, in a kmalloc'd buffer the
   caller frees, the header's lengths still the caller's to set. Input
   from the wire: every offset and length is checked here. */
#include <stdint.h>
#include <stddef.h>
#include "net.h"
#include "../proc.h"
#include "../kmalloc.h"
#include "../lib/string.h"
#include "../ns.h"

#define FQ_MAX 8
#define FQ_DATA 65536
#define FQ_UNITS (FQ_DATA / 8)          /* 8-byte units: one bit each */
#define FQ_HEAD 128

static struct fq {
    uint8_t used, v6, proto, first, last;
    uint8_t src[16], dst[16];
    uint32_t id;
    struct ns *net;                     /* (compared, never followed) */
    uint64_t until;
    size_t total;                       /* the data's length, known by the last fragment */
    size_t maxend;                      /* the furthest byte any fragment reached */
    size_t units;                       /* units had */
    size_t hlen;
    uint8_t head[FQ_HEAD];
    uint8_t *data;                      /* FQ_DATA bytes, then the bitmap */
} fqs[FQ_MAX];

static void fq_free(struct fq *q)
{
    kfree(q->data);
    q->data = 0;
    q->used = 0;
}

/* a namespace gone: what it was putting together */
void frag_ns_gone(struct ns *n)
{
    for (int i = 0; i < FQ_MAX; i++)
        if (fqs[i].used && fqs[i].net == n)
            fq_free(&fqs[i]);
}

long frag_in(int v6, const uint8_t *src, const uint8_t *dst, uint32_t id, uint8_t proto, const uint8_t *head,
             size_t hlen, size_t off, int more, const uint8_t *data, size_t n, uint8_t **out)
{
    *out = 0;
    if (n == 0 || off > 65535 || n > 65535 || off + n > 65535 || (off & 7) || (more && (n & 7)) ||
        hlen > FQ_HEAD || (off == 0 && !head))
        return -1;
    struct fq *q = 0, *spare = 0, *oldest = 0;
    for (int i = 0; i < FQ_MAX; i++) {
        struct fq *f = &fqs[i];
        if (f->used && ticks >= f->until)
            fq_free(f);                 /* (timed out: dropped) */
        if (!f->used) {
            if (!spare)
                spare = f;
            continue;
        }
        if (f->v6 == v6 && f->id == id && f->proto == proto && f->net == net_now() && !memcmp(f->src, src, 16) &&
            !memcmp(f->dst, dst, 16))
            q = f;
        if (!oldest || f->until < oldest->until)
            oldest = f;
    }
    if (!q) {
        if (!spare) {
            fq_free(oldest);
            spare = oldest;
        }
        uint8_t *m = kmalloc(FQ_DATA + FQ_UNITS / 8);
        if (!m)
            return -1;
        q = spare;
        memset(q, 0, sizeof *q);
        q->data = m;
        memset(m + FQ_DATA, 0, FQ_UNITS / 8);
        q->used = 1;
        q->v6 = (uint8_t)v6;
        q->proto = proto;
        q->id = id;
        q->net = net_now();
        memcpy(q->src, src, 16);
        memcpy(q->dst, dst, 16);
        q->until = ticks + (uint64_t)(v6 ? 60 : 30) * HZ;
    }
    uint8_t *map = q->data + FQ_DATA;
    size_t u0 = off / 8, u1 = (off + n + 7) / 8;       /* (u1 <= 8192: off + n <= 65535) */
    size_t had = 0;
    for (size_t u = u0; u < u1; u++)
        had += map[u >> 3] >> (u & 7) & 1;
    if (had) {
        if (had == u1 - u0 && !memcmp(q->data + off, data, n) &&
            (more ? !q->last || off + n <= q->total : q->last && q->total == off + n))
            return 0;                   /* (the same fragment again) */
        fq_free(q);
        return -1;                      /* (an overlap) */
    }
    if (!more) {
        if (q->last && q->total != off + n) {
            fq_free(q);
            return -1;
        }
        q->last = 1;
        q->total = off + n;
    }
    if (off + n > q->maxend)
        q->maxend = off + n;
    if (q->last && q->maxend > q->total) {
        fq_free(q);
        return -1;                      /* (data past the end) */
    }
    memcpy(q->data + off, data, n);
    for (size_t u = u0; u < u1; u++)
        map[u >> 3] |= (uint8_t)(1u << (u & 7));
    q->units += u1 - u0;
    if (off == 0) {
        memcpy(q->head, head, hlen);
        q->hlen = hlen;
        q->first = 1;
    }
    if (!q->first || !q->last || q->units != (q->total + 7) / 8)
        return 0;                       /* (kept: more to come) */
    long r = (long)(q->hlen + q->total);
    if (q->hlen + q->total > (size_t)(v6 ? 40 + 65535 : 65535)) {
        fq_free(q);
        return -1;
    }
    uint8_t *w = kmalloc((size_t)r);
    if (w) {
        memcpy(w, q->head, q->hlen);
        memcpy(w + q->hlen, q->data, q->total);
    }
    fq_free(q);
    *out = w;
    return w ? r : -1;
}

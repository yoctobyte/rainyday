/* rectangle sets (nt_rgn.h): GDI's regions. Combining walks the bands between all the rectangles' top and
   bottom edges and, in each, the cells between their left and right edges; a band the same as the one above
   it extends that one, so the result is disjoint, banded and as few rectangles as banding allows */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nt_rgn.h"

struct rset *rs_new(void)
{
    return calloc(1, sizeof(struct rset));
}

void rs_free(struct rset *s)
{
    if (s) {
        free(s->r);
        free(s);
    }
}

int rs_add(struct rset *s, int32_t l, int32_t t, int32_t r, int32_t b)
{
    if (l >= r || t >= b)
        return 0;
    if (s->n == s->cap) {
        int cap = s->cap ? s->cap * 2 : 8;
        void *p = realloc(s->r, (size_t)cap * sizeof *s->r);
        if (!p)
            return -1;
        s->r = p, s->cap = cap;
    }
    s->r[s->n][0] = l, s->r[s->n][1] = t, s->r[s->n][2] = r, s->r[s->n][3] = b;
    s->n++;
    return 0;
}

struct rset *rs_rect(const int32_t r[4])
{
    struct rset *s = rs_new();
    if (s && r)
        rs_add(s, r[0], r[1], r[2], r[3]);
    return s;
}

struct rset *rs_copy(const struct rset *s)
{
    struct rset *c = rs_new();
    for (int i = 0; c && s && i < s->n; i++)
        if (rs_add(c, s->r[i][0], s->r[i][1], s->r[i][2], s->r[i][3]) < 0) {
            rs_free(c);
            return 0;
        }
    return c;
}

static int cmp32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return x < y ? -1 : x > y;
}

static int uniq(int32_t *v, int n)
{
    qsort(v, (size_t)n, 4, cmp32);
    int o = 0;
    for (int i = 0; i < n; i++)
        if (!o || v[o - 1] != v[i])
            v[o++] = v[i];
    return o;
}

static int op(int mode, int a, int b)
{
    switch (mode) {
    case RS_AND: return a && b;
    case RS_OR: return a || b;
    case RS_XOR: return a != b;
    case RS_DIFF: return a && !b;
    default: return a;
    }
}

struct rset *rs_combine(const struct rset *a, const struct rset *b, int mode)
{
    static const struct rset none;
    if (!a)
        a = &none;
    if (!b || mode == RS_COPY)
        b = &none, mode = mode == RS_COPY ? RS_OR : mode;
    struct rset *out = rs_new();
    int na = a->n, nb = b->n, ne = 2 * (na + nb);
    int32_t *ys = malloc(((size_t)ne + 1) * 4), *xs = malloc(((size_t)ne + 1) * 4);
    int *ia = malloc(((size_t)na + 1) * sizeof(int)), *ib = malloc(((size_t)nb + 1) * sizeof(int));
    int32_t (*runs)[2] = malloc(((size_t)ne + 1) * sizeof *runs);
    if (!out || !ys || !xs || !ia || !ib || !runs) {
        rs_free(out);
        out = 0;
        goto done;
    }
    int ny = 0;
    for (int i = 0; i < na; i++)
        ys[ny++] = a->r[i][1], ys[ny++] = a->r[i][3];
    for (int i = 0; i < nb; i++)
        ys[ny++] = b->r[i][1], ys[ny++] = b->r[i][3];
    ny = uniq(ys, ny);
    int prev_start = 0, prev_n = -1;
    int32_t prev_y1 = 0;
    for (int j = 0; j + 1 < ny; j++) {
        int32_t y0 = ys[j], y1 = ys[j + 1];
        int ca = 0, cb = 0, nx = 0;
        for (int i = 0; i < na; i++)
            if (a->r[i][1] <= y0 && a->r[i][3] >= y1)
                ia[ca++] = i, xs[nx++] = a->r[i][0], xs[nx++] = a->r[i][2];
        for (int i = 0; i < nb; i++)
            if (b->r[i][1] <= y0 && b->r[i][3] >= y1)
                ib[cb++] = i, xs[nx++] = b->r[i][0], xs[nx++] = b->r[i][2];
        nx = uniq(xs, nx);
        int nr = 0;
        for (int k = 0; k + 1 < nx; k++) {
            int32_t x0 = xs[k], x1 = xs[k + 1];
            int in_a = 0, in_b = 0;
            for (int i = 0; i < ca && !in_a; i++)
                in_a = a->r[ia[i]][0] <= x0 && a->r[ia[i]][2] >= x1;
            for (int i = 0; i < cb && !in_b; i++)
                in_b = b->r[ib[i]][0] <= x0 && b->r[ib[i]][2] >= x1;
            if (!op(mode, in_a, in_b))
                continue;
            if (nr && runs[nr - 1][1] == x0)
                runs[nr - 1][1] = x1;
            else
                runs[nr][0] = x0, runs[nr][1] = x1, nr++;
        }
        int same = prev_n == nr && prev_y1 == y0 && nr > 0;
        for (int i = 0; same && i < nr; i++)
            same = out->r[prev_start + i][0] == runs[i][0] && out->r[prev_start + i][2] == runs[i][1];
        if (same) {
            for (int i = 0; i < nr; i++)
                out->r[prev_start + i][3] = y1;
        } else {
            prev_start = out->n, prev_n = nr;
            for (int i = 0; i < nr; i++)
                if (rs_add(out, runs[i][0], y0, runs[i][1], y1) < 0) {
                    rs_free(out);
                    out = 0;
                    goto done;
                }
        }
        prev_y1 = y1;
    }
done:
    free(ys);
    free(xs);
    free(ia);
    free(ib);
    free(runs);
    return out;
}

struct rset *rs_norm(const struct rset *s)
{
    return rs_combine(s, 0, RS_OR);
}

int rs_kind(const struct rset *s)
{
    return !s || !s->n ? 1 : s->n == 1 ? 2 : 3;
}

void rs_box(const struct rset *s, int32_t b[4])
{
    b[0] = b[1] = b[2] = b[3] = 0;
    for (int i = 0; s && i < s->n; i++) {
        if (!i || s->r[i][0] < b[0])
            b[0] = s->r[i][0];
        if (!i || s->r[i][1] < b[1])
            b[1] = s->r[i][1];
        if (!i || s->r[i][2] > b[2])
            b[2] = s->r[i][2];
        if (!i || s->r[i][3] > b[3])
            b[3] = s->r[i][3];
    }
}

void rs_offset(struct rset *s, int32_t dx, int32_t dy)
{
    for (int i = 0; s && i < s->n; i++)
        s->r[i][0] += dx, s->r[i][2] += dx, s->r[i][1] += dy, s->r[i][3] += dy;
}

int rs_has(const struct rset *s, int32_t x, int32_t y)
{
    for (int i = 0; s && i < s->n; i++)
        if (x >= s->r[i][0] && x < s->r[i][2] && y >= s->r[i][1] && y < s->r[i][3])
            return 1;
    return 0;
}

int rs_touches(const struct rset *s, const int32_t r[4])
{
    for (int i = 0; s && i < s->n; i++)
        if (r[0] < s->r[i][2] && r[2] > s->r[i][0] && r[1] < s->r[i][3] && r[3] > s->r[i][1])
            return 1;
    return 0;
}

int rs_equal(const struct rset *a, const struct rset *b)
{
    struct rset *x = rs_combine(a, b, RS_XOR);
    int eq = x && !x->n;
    rs_free(x);
    return eq;
}

/* (the rows' spans gathered, then normalised: rows alike merge into one band) */
static struct rset *rows_done(struct rset *s)
{
    struct rset *n = s ? rs_norm(s) : 0;
    rs_free(s);
    return n;
}

struct rset *rs_ellipse(int32_t l, int32_t t, int32_t r, int32_t b)
{
    if (l > r) {
        int32_t x = l;
        l = r, r = x;
    }
    if (t > b) {
        int32_t x = t;
        t = b, b = x;
    }
    struct rset *s = rs_new();
    double cx = (l + r) / 2.0, cy = (t + b) / 2.0, a = (r - l) / 2.0, e = (b - t) / 2.0;
    for (int32_t y = t; s && y < b && e > 0; y++) {
        double yy = (y + 0.5 - cy) / e, k = 1 - yy * yy;
        if (k <= 0)
            continue;
        double dx = a * sqrt(k);
        rs_add(s, (int32_t)floor(cx - dx + 0.5), y, (int32_t)floor(cx + dx + 0.5), y + 1);
    }
    return rows_done(s);
}

struct rset *rs_round_rect(int32_t l, int32_t t, int32_t r, int32_t b, int32_t ew, int32_t eh)
{
    if (l > r) {
        int32_t x = l;
        l = r, r = x;
    }
    if (t > b) {
        int32_t x = t;
        t = b, b = x;
    }
    ew = ew < 0 ? -ew : ew, eh = eh < 0 ? -eh : eh;
    if (ew > r - l)
        ew = r - l;
    if (eh > b - t)
        eh = b - t;
    if (ew < 2 || eh < 2) {
        int32_t q[4] = { l, t, r, b };
        return rs_rect(q);
    }
    struct rset *s = rs_new();
    double hw = ew / 2.0, hh = eh / 2.0;
    for (int32_t y = t; s && y < b; y++) {
        double yc = y + 0.5, d = 0;
        if (yc < t + hh)
            d = (t + hh - yc) / hh;
        else if (yc > b - hh)
            d = (yc - (b - hh)) / hh;
        double k = 1 - d * d, inset = k > 0 ? hw - hw * sqrt(k) : hw;
        rs_add(s, (int32_t)floor(l + inset + 0.5), y, (int32_t)floor(r - inset + 0.5), y + 1);
    }
    return rows_done(s);
}

struct cross { double x; int dir; };

static int cmp_cross(const void *a, const void *b)
{
    double x = ((const struct cross *)a)->x, y = ((const struct cross *)b)->x;
    return x < y ? -1 : x > y;
}

/* polygons (closed; points x,y pairs, counts per polygon): ALTERNATE, or WINDING (nonzero); a pixel in when
   its centre is */
struct rset *rs_polygons(const int32_t *pts, const uint32_t *counts, uint32_t npolys, int winding)
{
    uint32_t total = 0;
    for (uint32_t i = 0; i < npolys; i++)
        total += counts[i];
    struct rset *s = rs_new();
    struct cross *cr = total ? malloc(total * sizeof *cr) : 0;
    if (!s || !cr) {
        free(cr);
        return s;
    }
    int32_t miny = pts[1], maxy = pts[1];
    for (uint32_t i = 0; i < total; i++) {
        if (pts[2 * i + 1] < miny)
            miny = pts[2 * i + 1];
        if (pts[2 * i + 1] > maxy)
            maxy = pts[2 * i + 1];
    }
    if (maxy - miny > 65536)
        maxy = miny + 65536;
    for (int32_t y = miny; y < maxy; y++) {
        double yc = y + 0.5;
        int n = 0;
        uint32_t base = 0;
        for (uint32_t p = 0; p < npolys; p++) {
            for (uint32_t i = 0; i < counts[p]; i++) {
                const int32_t *a = pts + 2 * (base + i), *b = pts + 2 * (base + (i + 1) % counts[p]);
                if (a[1] == b[1])
                    continue;
                int32_t lo = a[1] < b[1] ? a[1] : b[1], hi = a[1] < b[1] ? b[1] : a[1];
                if (yc < lo || yc >= hi)
                    continue;
                cr[n].x = a[0] + (yc - a[1]) * (b[0] - a[0]) / (double)(b[1] - a[1]);
                cr[n++].dir = b[1] > a[1] ? 1 : -1;
            }
            base += counts[p];
        }
        qsort(cr, (size_t)n, sizeof *cr, cmp_cross);
        int wn = 0;
        for (int i = 0; i + 1 < n; i++) {
            wn += cr[i].dir;
            int in = winding ? wn != 0 : (i & 1) == 0;
            if (in)
                rs_add(s, (int32_t)floor(cr[i].x + 0.5), y, (int32_t)floor(cr[i + 1].x + 0.5), y + 1);
        }
    }
    free(cr);
    return rows_done(s);
}

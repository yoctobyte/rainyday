/* NNT's win32k (ticket 0084, M4): the top-level windows as the display
   backend sees them (w32k_backend.h). Each shown top-level window gets a
   backend window; its surface's damage is gathered and presented at
   display_flush (after each win32k call that drew).

   The "dump" backend: NNT_DISPLAY=dump:DIR writes each presented window's
   pixels to DIR/<its title>.ppm (P6), for tests and for looking. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "w32k.h"
#include "w32k_backend.h"

/* ---- dump ---- */

static char dump_dir[256];

struct bk_window { uint64_t hwnd; char title[128]; };

static int dump_init(const char *arg)
{
    snprintf(dump_dir, sizeof dump_dir, "%s", arg && *arg ? arg : ".");
    return 0;
}

static struct bk_window *dump_create(uint64_t hwnd, int kind, struct bk_window *owner, int32_t x, int32_t y,
                                     int32_t w, int32_t h)
{
    (void)kind, (void)owner, (void)x, (void)y, (void)w, (void)h;
    struct bk_window *b = calloc(1, sizeof *b);
    if (b) {
        b->hwnd = hwnd;
        snprintf(b->title, sizeof b->title, "%llx", (unsigned long long)hwnd);
    }
    return b;
}

static void dump_destroy(struct bk_window *b) { free(b); }
static void dump_configure(struct bk_window *b, int32_t x, int32_t y, int32_t w, int32_t h) { (void)b, (void)x, (void)y, (void)w, (void)h; }
static void dump_show(struct bk_window *b, int shown) { (void)b, (void)shown; }

static void dump_title(struct bk_window *b, const char *t)
{
    size_t o = 0;
    for (; *t && o + 1 < sizeof b->title; t++)  /* (a file name: no slashes, no dots first) */
    {
        char ch = (*t == '/' || (*t == '.' && !o) || (unsigned char)*t < 32) ? '_' : *t;
        b->title[o++] = ch;
    }
    if (o)
        b->title[o] = 0;
}

static void dump_present(struct bk_window *b, const uint32_t *px, int32_t w, int32_t h, const int32_t d[4])
{
    (void)d;
    char p[512], tmp[520];
    snprintf(p, sizeof p, "%s/%s.ppm", dump_dir, b->title);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    fprintf(f, "P6\n%d %d\n255\n", (int)w, (int)h);
    for (int32_t i = 0; i < w * h; i++) {
        uint8_t rgb[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
        fwrite(rgb, 3, 1, f);
    }
    if (fclose(f) == 0)
        rename(tmp, p);
    else
        unlink(tmp);
}

static const struct backend dump = {
    "dump", BK_CAN_POSITION, dump_init, dump_create, dump_destroy, dump_configure, dump_show, dump_title, dump_present,
};

static const struct backend *backends[] = { &dump, 0 };

/* ---- the top-level windows ---- */

static const struct backend *bk;

#define NTOP 256
static struct top {
    uint32_t w;                         /* the window (offset) */
    struct bk_window *b;
    int shown;
    int32_t damage[4];                  /* l t r b; empty: l >= r */
} tops[NTOP];

void display_init(void)
{
    const char *e = getenv("NNT_DISPLAY");
    if (!e || !*e)
        return;                         /* (none: windows draw, nothing shows) */
    const char *colon = strchr(e, ':');
    size_t n = colon ? (size_t)(colon - e) : strlen(e);
    for (int i = 0; backends[i]; i++)
        if (strlen(backends[i]->name) == n && !strncmp(backends[i]->name, e, n)) {
            if (backends[i]->init(colon ? colon + 1 : 0) == 0)
                bk = backends[i];
            else
                fprintf(stderr, "nnt: display %s: not available\n", e);
            return;
        }
    fprintf(stderr, "nnt: display %s: no such backend\n", e);
}

static struct top *top_find(uint32_t w, int make)
{
    struct top *f = 0;
    for (int i = 0; i < NTOP; i++) {
        if (tops[i].w == w)
            return &tops[i];
        if (!tops[i].w && !f)
            f = &tops[i];
    }
    if (!make || !f)
        return 0;
    memset(f, 0, sizeof *f);
    f->w = w;
    return f;
}

static void rect_of(uint32_t w, int32_t r[4])
{
    memcpy(r, AREA(w + W32K_WND_rcWindow), 16);
}

static void title_of(uint32_t w, char *out, size_t n)
{
    uint32_t len = A32(w + W32K_WND_strName + W32K_LARGE_UNICODE_STRING_Length) / 2;
    uint64_t buf = A64(w + W32K_WND_strName + W32K_LARGE_UNICODE_STRING_Buffer);
    size_t o = 0;
    for (uint32_t i = 0; buf && i < len && o + 5 < n; i++)
        o += utf8(((uint16_t *)AREA(OFF(buf)))[i], out + o);
    out[o] = 0;
}

void display_shown(uint32_t w, int shown)
{
    struct top *t = top_find(w, shown);
    if (!t || !bk)
        return;
    if (shown && !t->b) {
        int32_t r[4];
        char title[256];
        rect_of(w, r);
        uint32_t style = A32(w + W32K_WND_style);
        uint64_t owner = A64(w + W32K_WND_spwndOwner);
        struct top *o = owner ? top_find(OFF(owner), 0) : 0;
        t->b = bk->create(A64(w + W32K_WND_head + W32K_THRDESKHEAD_h), (style & 0x80000000u) ? BK_POPUP : BK_TOPLEVEL,
                          o ? o->b : 0, r[0], r[1], r[2] - r[0], r[3] - r[1]);
        if (!t->b)
            return;
        title_of(w, title, sizeof title);
        bk->title(t->b, title);
    }
    if (t->b && t->shown != shown)
        bk->show(t->b, shown);
    t->shown = shown;
    if (shown) {                        /* (all of it, once shown) */
        int32_t r[4];
        rect_of(w, r);
        int32_t all[4] = { 0, 0, r[2] - r[0], r[3] - r[1] };
        display_damage(w, all);
    }
}

void display_moved(uint32_t w)
{
    struct top *t = top_find(w, 0);
    if (!t || !t->b)
        return;
    int32_t r[4];
    rect_of(w, r);
    bk->configure(t->b, r[0], r[1], r[2] - r[0], r[3] - r[1]);
}

void display_titled(uint32_t w)
{
    struct top *t = top_find(w, 0);
    char title[256];
    if (!t || !t->b)
        return;
    title_of(w, title, sizeof title);
    bk->title(t->b, title);
}

void display_gone(uint32_t w)
{
    struct top *t = top_find(w, 0);
    if (!t)
        return;
    if (t->b)
        bk->destroy(t->b);
    memset(t, 0, sizeof *t);
}

void display_damage(uint32_t w, const int32_t r[4])
{
    struct top *t = top_find(w, 0);
    if (!t || !t->shown || r[0] >= r[2] || r[1] >= r[3])
        return;
    int32_t *d = t->damage;
    if (d[0] >= d[2]) {
        memcpy(d, r, 16);
        return;
    }
    if (r[0] < d[0]) d[0] = r[0];
    if (r[1] < d[1]) d[1] = r[1];
    if (r[2] > d[2]) d[2] = r[2];
    if (r[3] > d[3]) d[3] = r[3];
}

const uint32_t *gdi_surface(uint32_t top, int *width, int *height);

void display_flush(void)
{
    if (!bk)
        return;
    for (int i = 0; i < NTOP; i++) {
        struct top *t = &tops[i];
        if (!t->w || !t->b || !t->shown || t->damage[0] >= t->damage[2])
            continue;
        int width, height;
        const uint32_t *px = gdi_surface(t->w, &width, &height);
        if (px)
            bk->present(t->b, px, width, height, t->damage);
        memset(t->damage, 0, sizeof t->damage);
    }
}

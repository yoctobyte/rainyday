/* NNT's win32k (ticket 0084, M4): GDI, as ReactOS's gdi32 expects it.
   gdi32 finds its objects through the GDI handle table in the shared area
   (GDI_TABLE_ENTRY: the owner's pid, the type, UserData), and keeps what
   it changes itself (a DC's brush, colours, origins: DC_ATTR; a brush's
   colour: BRUSH_ATTR) in memory of its own that win32k reads: here one
   file per process ($NNT_WIN32K-gdi-PID), mapped read-write by NNT and the
   client (at NtGdiInit). It batches small commands (PatBlt and kin) in its
   TEB, which win32k runs at the thread's next win32k call
   (gdi_batch_flush, from the dispatcher).

   Pixels: each top-level window has a surface (32 bits a pixel,
   0x00RRGGBB), the size of its window rectangle; a DC on a window draws
   into its top-level's surface at the window's (client's) offset, clipped
   to the window's client area. The backends (w32k_backend.h) show them.

   So far: stock objects, the system colours' brushes, solid brushes,
   window DCs (GetDC, GetDCEx, BeginPaint), PatBlt (batched or not) with
   PATCOPY, BLACKNESS, WHITENESS, GetPixel. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "w32k.h"
#include "w32k_backend.h"

#define GDI_HANDLE_STOCK 0x00800000u
#define LO_DC 0x00010000u
#define LO_BRUSH 0x00100000u
#define LO_PEN 0x00300000u
#define LO_FONT 0x000A0000u
#define LO_PALETTE 0x00080000u
#define LO_BITMAP 0x00050000u
#define BASETYPE(t) (((t) >> 16) & 0x1F)

#define GDI_FILE_SIZE (1u << 20)

/* ---- objects ---- */

struct gobj {
    uint32_t type;                      /* LO_* */
    int pid;                            /* (0: the system's: stock objects, system colours) */
    uint32_t attr;                      /* its attribute block: offset in its process's file (0: none) */
    uint32_t color;                     /* brushes, pens: COLORREF; ~0u: a null one */
    uint32_t w;                         /* DCs: the window (offset; 0: the screen) */
    int client;                         /* DCs: its client area (else the whole window) */
};

#define NGOBJ 0x10000
static struct gobj *gobjs[NGOBJ];       /* by the handle's index */
static uint16_t reuse[NGOBJ];

#define GE(i) (OFF_GDI + (uint32_t)(i) * W32K_GDI_TABLE_ENTRY_SIZE)

static uint64_t gobj_new(uint32_t type, int pid, int stock, struct gobj **out)
{
    for (uint32_t i = 16; i < NGOBJ; i++) {     /* (0..15: never handles) */
        if (gobjs[i])
            continue;
        struct gobj *o = calloc(1, sizeof *o);
        if (!o)
            return 0;
        o->type = type;
        o->pid = pid;
        gobjs[i] = o;
        reuse[i]++;
        uint32_t upper = (type | (stock ? GDI_HANDLE_STOCK : 0)) >> 16 | (uint32_t)(reuse[i] & 0xFF) << 8;
        uint32_t e = GE(i);
        A64(e + W32K_GDI_TABLE_ENTRY_KernelData) = SP(e);     /* (anything not 0) */
        A32(e + W32K_GDI_TABLE_ENTRY_ProcessId) = (uint32_t)NT_ID(pid);   /* (0: the system's) */
        *(uint16_t *)AREA(e + W32K_GDI_TABLE_ENTRY_FullUnique) = (uint16_t)upper;
        *AREA(e + W32K_GDI_TABLE_ENTRY_ObjectType) = (uint8_t)BASETYPE(type);
        *AREA(e + W32K_GDI_TABLE_ENTRY_Flags) = stock ? 1 /* GDI_ENTRY_UNDELETABLE */ : 0;
        A64(e + W32K_GDI_TABLE_ENTRY_UserData) = 0;
        *out = o;
        return (uint64_t)upper << 16 | i;
    }
    return 0;
}

static struct gobj *gobj_get(uint64_t h, uint32_t type)
{
    uint32_t i = (uint32_t)(h & 0xFFFF);
    struct gobj *o = gobjs[i];
    if (!o || ((h >> 16) & 0x7F) != (type >> 16) || (uint16_t)(h >> 16) != *(uint16_t *)AREA(GE(i) + W32K_GDI_TABLE_ENTRY_FullUnique))
        return 0;
    return o;
}

/* ---- each process's attribute file ---- */

#define NGPROC 64
static struct gp {
    int pid;
    uint8_t *view;                      /* NNT's */
    uint64_t client;                    /* the client's (0: not yet) */
    uint8_t used[GDI_FILE_SIZE / 64];   /* 64-byte slots */
    char path[300];
} gprocs[NGPROC];

static struct gp *gp_of(int pid)
{
    for (int i = 0; i < NGPROC; i++)
        if (gprocs[i].pid == pid)
            return &gprocs[i];
    return 0;
}

/* an attribute block of n bytes in pid's file: its offset (0: none) */
static uint32_t attr_alloc(int pid, uint32_t n)
{
    struct gp *g = gp_of(pid);
    uint32_t k = (n + 63) / 64;
    if (!g || !g->client)
        return 0;
    for (uint32_t i = 1; i + k <= GDI_FILE_SIZE / 64; i++) {
        uint32_t j = 0;
        while (j < k && !g->used[i + j])
            j++;
        if (j == k) {
            memset(g->used + i, 1, k);
            g->used[i] = (uint8_t)(k < 255 ? k : 255);
            memset(g->view + i * 64, 0, k * 64);
            return i * 64;
        }
        i += j;
    }
    return 0;
}

static void attr_free(int pid, uint32_t off)
{
    struct gp *g = gp_of(pid);
    if (!g || !off)
        return;
    uint32_t i = off / 64, k = g->used[i];
    memset(g->used + i, 0, k ? k : 1);
}

static uint8_t *attr_ptr(int pid, uint32_t off)
{
    struct gp *g = gp_of(pid);
    return g && off ? g->view + off : 0;
}

/* (the object's UserData: the client's address of its block) */
static void gobj_attr(uint64_t h, struct gobj *o, uint32_t off)
{
    struct gp *g = gp_of(o->pid);
    o->attr = off;
    A64(GE(h & 0xFFFF) + W32K_GDI_TABLE_ENTRY_UserData) = g && off ? g->client + off : 0;
}

static void gobj_free(uint64_t h)
{
    uint32_t i = (uint32_t)(h & 0xFFFF);
    struct gobj *o = gobjs[i];
    if (!o)
        return;
    attr_free(o->pid, o->attr);
    memset(AREA(GE(i)), 0, W32K_GDI_TABLE_ENTRY_SIZE);
    free(o);
    gobjs[i] = 0;
}

/* the file made (NNT's view); the client maps it in nt_w32k.c's attach (gdi_file_path) */
const char *gdi_file_open(int pid)
{
    struct gp *g = gp_of(pid);
    if (g)
        return g->path;
    for (int i = 0; i < NGPROC && !g; i++)
        if (!gprocs[i].pid)
            g = &gprocs[i];
    if (!g)
        return 0;
    memset(g, 0, sizeof *g);
    const char *base = getenv("NNT_WIN32K") ? getenv("NNT_WIN32K") : "/run/nnt-win32k";
    snprintf(g->path, sizeof g->path, "%s-gdi-%d", base, pid);
    int fd = open(g->path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || ftruncate(fd, GDI_FILE_SIZE) < 0) {
        fprintf(stderr, "nnt: gdi: %s: %s\n", g->path, strerror(errno));
        if (fd >= 0)
            close(fd);
        return 0;
    }
    void *m = mmap(0, GDI_FILE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) {
        unlink(g->path);
        return 0;
    }
    g->view = m;
    g->pid = pid;
    return g->path;
}

/* the client mapped it at base (0: it failed): the file's name goes, the mappings stay */
void gdi_file_mapped(int pid, uint64_t base)
{
    struct gp *g = gp_of(pid);
    if (!g)
        return;
    unlink(g->path);
    g->client = base;
}

/* ---- the system's objects: stock objects, the system colours' brushes ---- */

static uint64_t stock[20];

static uint64_t make_brush(int pid, uint32_t color, int stock_obj, uint32_t type)
{
    struct gobj *o;
    uint64_t h = gobj_new(type, pid, stock_obj, &o);
    if (h)
        o->color = color;
    return h;
}

void gdi_init(void)
{
    static const uint32_t brushes[6] = { 0xFFFFFF, 0xC0C0C0, 0x808080, 0x404040, 0x000000, ~0u };
    for (int i = 0; i < 6; i++)
        stock[i] = make_brush(0, brushes[i], 1, LO_BRUSH);
    stock[6] = make_brush(0, 0xFFFFFF, 1, LO_PEN);      /* WHITE_PEN */
    stock[7] = make_brush(0, 0x000000, 1, LO_PEN);      /* BLACK_PEN */
    stock[8] = make_brush(0, ~0u, 1, LO_PEN);           /* NULL_PEN */
    stock[18] = make_brush(0, 0xFFFFFF, 1, LO_BRUSH);   /* DC_BRUSH: (the DC's colour, crBrushClr) */
    stock[19] = make_brush(0, 0x000000, 1, LO_PEN);     /* DC_PEN */
    /* (fonts 10-14, 16, 17 and the palette 15: later, with text) */
    for (int i = 0; i < 31; i++)        /* the system colours' brushes (gpsi->ahbrSystem) */
        A64(OFF_SI + W32K_SERVERINFO_ahbrSystem + 8 * (uint32_t)i) =
            make_brush(0, A32(OFF_SI + W32K_SERVERINFO_argbSystem + 4 * (uint32_t)i), 1, LO_BRUSH);
    A64(OFF_SI + W32K_SERVERINFO_hbrGray) = stock[2];
}

/* ---- surfaces ---- */

struct surf { uint32_t w;               /* its window (top-level) */
              int width, height; uint32_t *px;
              int fd;                   /* the pixels' memory (a memfd: shared with out-of-process backends) */
              uint32_t gen; };          /* (a new buffer: a new generation) */
#define NSURF 256
static struct surf surfs[NSURF];

static int32_t *rc(uint32_t w, int client)
{
    return (int32_t *)AREA(w + (client ? W32K_WND_rcClient : W32K_WND_rcWindow));
}

/* the top-level window a window is in */
static uint32_t top_of(uint32_t w)
{
    uint32_t desk = win_desktop();
    for (int n = 0; w && n < 64; n++) {
        uint64_t p = A64(w + W32K_WND_spwndParent);
        if (!p || OFF(p) == desk)
            return w;
        w = OFF(p);
    }
    return w;
}

/* a surface's pixels: shared memory (memfd; a file unlinked in $NNT_WIN32K's directory if not), zeroed */
static uint32_t *surf_mem(int width, int height, int *fd)
{
    size_t n = (size_t)width * (size_t)height * 4;
    int f = memfd_create("nnt-surface", MFD_CLOEXEC);
    if (f < 0) {
        if (verbose)
            fprintf(stderr, "nnt:   memfd_create: %s\n", strerror(errno));
        char p[300];
        snprintf(p, sizeof p, "%s-surface-XXXXXX", getenv("NNT_WIN32K") ? getenv("NNT_WIN32K") : "/run/nnt-win32k");
        f = mkostemp(p, O_CLOEXEC);
        if (f >= 0)
            unlink(p);
    }
    if (f < 0 || ftruncate(f, (off_t)n) < 0) {
        if (f >= 0)
            close(f);
        return 0;
    }
    void *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    if (m == MAP_FAILED) {
        close(f);
        return 0;
    }
    *fd = f;
    return m;
}

static void surf_unmem(struct surf *f)
{
    if (f->px) {
        munmap(f->px, (size_t)f->width * (size_t)f->height * 4);
        close(f->fd);
    }
    f->px = 0;
}

/* a top-level window's surface, (re)made to its size */
static struct surf *surf_of(uint32_t top, int make)
{
    struct surf *f = 0;
    int32_t *r = rc(top, 0);
    int width = r[2] - r[0], height = r[3] - r[1];
    for (int i = 0; i < NSURF; i++) {
        if (surfs[i].w == top) {
            f = &surfs[i];
            break;
        }
        if (!surfs[i].w && !f && make)
            f = &surfs[i];
    }
    if (!f)
        return 0;
    if (f->w != top || f->width != width || f->height != height) {
        if (width <= 0 || height <= 0 || width > 16384 || height > 16384)
            return 0;
        int fd = -1;
        uint32_t *px = surf_mem(width, height, &fd);
        if (!px)
            return 0;
        if (f->w == top && f->px) {     /* (resized: what fits kept) */
            for (int y = 0; y < height && y < f->height; y++)
                memcpy(px + (size_t)y * (size_t)width, f->px + (size_t)y * (size_t)f->width,
                       4 * (size_t)(width < f->width ? width : f->width));
        }
        surf_unmem(f);
        static uint32_t gens;
        f->gen = ++gens;
        f->fd = fd;
        f->w = top;
        f->px = px;
        f->width = width;
        f->height = height;
    }
    return f;
}

void gdi_window_gone(uint32_t w)
{
    display_gone(w);
    for (int i = 0; i < NSURF; i++)
        if (surfs[i].w == w) {
            surf_unmem(&surfs[i]);
            memset(&surfs[i], 0, sizeof surfs[i]);
        }
    for (uint32_t i = 0; i < NGOBJ; i++)
        if (gobjs[i] && gobjs[i]->type == LO_DC && gobjs[i]->w == w)
            gobjs[i]->w = 0;            /* (its DCs now draw nowhere) */
}

/* a DC's target: the surface, the DC's origin on it, its clip (on the surface) */
struct target { uint32_t top; struct surf *s; int32_t ox, oy, clip[4]; };

static int target_of(struct gobj *dc, struct target *t)
{
    if (!dc->w)
        return -1;
    uint32_t top = top_of(dc->w);
    t->top = top;
    t->s = surf_of(top, 1);
    if (!t->s)
        return -1;
    int32_t *tr = rc(top, 0), *r = rc(dc->w, dc->client);
    t->ox = r[0] - tr[0];
    t->oy = r[1] - tr[1];
    t->clip[0] = t->ox;
    t->clip[1] = t->oy;
    t->clip[2] = t->ox + (r[2] - r[0]);
    t->clip[3] = t->oy + (r[3] - r[1]);
    /* (clipped to its parents' client areas: later, with children drawn) */
    if (t->clip[0] < 0)
        t->clip[0] = 0;
    if (t->clip[1] < 0)
        t->clip[1] = 0;
    if (t->clip[2] > t->s->width)
        t->clip[2] = t->s->width;
    if (t->clip[3] > t->s->height)
        t->clip[3] = t->s->height;
    return 0;
}

static uint32_t to_px(uint32_t colorref)      /* 0x00BBGGRR -> 0x00RRGGBB */
{
    return (colorref & 0xFF) << 16 | (colorref & 0xFF00) | (colorref >> 16 & 0xFF);
}

static void fill(struct target *t, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t px)
{
    if (w < 0) {
        x += w;
        w = -w;
    }
    if (h < 0) {
        y += h;
        h = -h;
    }
    int32_t x0 = t->ox + x, y0 = t->oy + y, x1 = x0 + w, y1 = y0 + h;
    if (x0 < t->clip[0]) x0 = t->clip[0];
    if (y0 < t->clip[1]) y0 = t->clip[1];
    if (x1 > t->clip[2]) x1 = t->clip[2];
    if (y1 > t->clip[3]) y1 = t->clip[3];
    for (int32_t yy = y0; yy < y1; yy++)
        for (int32_t xx = x0; xx < x1; xx++)
            t->s->px[(size_t)yy * (size_t)t->s->width + (size_t)xx] = px;
    int32_t d[4] = { x0, y0, x1, y1 };
    display_damage(t->top, d);
}

/* ---- PatBlt ---- */

#define PATCOPY 0x00F00021u
#define BLACKNESS 0x00000042u
#define WHITENESS 0x00FF0062u

/* the colour a brush paints with in a DC (dc_brush: the DC's own colour, for DC_BRUSH); ~0u: nothing */
static uint32_t brush_color(uint64_t hbr, uint32_t dc_brush)
{
    if (hbr == stock[18])
        return dc_brush;
    struct gobj *b = gobj_get(hbr, LO_BRUSH);
    return b ? b->color : ~0u;
}

static int pat_blt(struct gobj *dc, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rop, uint64_t hbr,
                   uint32_t dc_brush, int32_t vx, int32_t vy)
{
    struct target t;
    if (verbose)
        fprintf(stderr, "nnt:   PatBlt %d,%d %dx%d rop %#x brush %#llx\n", x, y, w, h, rop, (unsigned long long)hbr);
    if (target_of(dc, &t))
        return 0;
    uint32_t color;
    if (rop == PATCOPY) {
        color = brush_color(hbr, dc_brush);
        if (color == ~0u)
            return 1;                   /* (a null brush paints nothing) */
    } else if (rop == BLACKNESS)
        color = 0;
    else if (rop == WHITENESS)
        color = 0xFFFFFF;
    else {
        fprintf(stderr, "nnt: PatBlt: raster operation %#x not implemented\n", rop);
        return 0;
    }
    t.ox += vx;
    t.oy += vy;
    fill(&t, x, y, w, h, to_px(color));
    return 1;
}

/* NtGdiPatBlt(hdc, x, y, w, h, rop) */
void nt_gdi_pat_blt(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    if (!a) {
        done_value(c, 0);
        return;
    }
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    done_value(c, (uint64_t)pat_blt(dc, (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3),
                                    (int32_t)arg(c, 4), (uint32_t)arg(c, 5), *(uint64_t *)(a + W32K_DC_ATTR_hbrush),
                                    *(uint32_t *)(a + W32K_DC_ATTR_crBrushClr), vo[0] - wo[0], vo[1] - wo[1]));
}

/* ---- the TEB's batch: run at the thread's next win32k call ---- */

#define BATCH_BUF 1240

void gdi_batch_flush(struct call *c)
{
    uint32_t count = 0;
    uint64_t teb = c->q.teb;
    if (!teb || !w32k_area || peek(c->q.pid, teb + W32K_TEB_GdiBatchCount, &count, 4) || !count)
        return;
    struct { uint32_t offset, pad; uint64_t hdc; uint8_t buf[BATCH_BUF]; } b;
    if (peek(c->q.pid, teb + W32K_TEB_GdiTebBatch, &b, 16))
        return;
    uint32_t n = b.offset < BATCH_BUF ? b.offset : BATCH_BUF;
    if (n && peek(c->q.pid, teb + W32K_TEB_GdiTebBatch + 16, b.buf, n))
        n = 0;
    struct gobj *dc = gobj_get(b.hdc, LO_DC);
    for (uint32_t at = 0; at + 4 <= n;) {
        uint16_t size = *(uint16_t *)(b.buf + at), cmd = *(uint16_t *)(b.buf + at + 2);
        if (size < 4 || at + size > n)
            break;
        const uint8_t *p = b.buf + at;
        switch (cmd) {
        case 0:                         /* GdiBCPatBlt */
            if (dc && size >= W32K_GDIBSPATBLT_SIZE) {
                const int32_t *vo = (const int32_t *)(p + W32K_GDIBSPATBLT_ptlViewportOrg);
                pat_blt(dc, *(const int32_t *)(p + W32K_GDIBSPATBLT_nXLeft), *(const int32_t *)(p + W32K_GDIBSPATBLT_nYLeft),
                        *(const int32_t *)(p + W32K_GDIBSPATBLT_nWidth), *(const int32_t *)(p + W32K_GDIBSPATBLT_nHeight),
                        *(const uint32_t *)(p + W32K_GDIBSPATBLT_dwRop), *(const uint64_t *)(p + W32K_GDIBSPATBLT_hbrush),
                        *(const uint32_t *)(p + W32K_GDIBSPATBLT_crBrushClr), vo[0], vo[1]);
            }
            break;
        case 7:                         /* GdiBCDelObj */
        case 8: {                       /* GdiBCDelRgn */
            uint64_t h = *(const uint64_t *)(p + W32K_GDIBSOBJECT_hgdiobj);
            struct gobj *o = gobjs[h & 0xFFFF];
            if (o && o->pid == c->q.pid && !(h & GDI_HANDLE_STOCK))
                gobj_free(h);
            break;
        }
        case 6:                         /* GdiBCSelObj: (fonts: later) */
            break;
        default:
            fprintf(stderr, "nnt: gdi batch: command %u not implemented\n", cmd);
            break;
        }
        at += (size + 3u) & ~3u;
    }
    uint32_t zero[4] = { 0, 0, 0, 0 };
    poke(c->q.pid, teb + W32K_TEB_GdiTebBatch, zero, 16);
    poke(c->q.pid, teb + W32K_TEB_GdiBatchCount, zero, 4);
}

/* NtGdiFlush, NtGdiFlushUserBatch: (the batch ran on the way in) */
void nt_gdi_flush(struct call *c)
{
    done_value(c, 0);
}

/* ---- DCs ---- */

/* a DC on window w (its client area, or all of it); 0: none */
uint64_t gdi_dc_make(struct call *c, uint32_t w, int client)
{
    struct gobj *o;
    uint32_t a = attr_alloc(c->q.pid, W32K_DC_ATTR_SIZE);
    uint64_t h = a ? gobj_new(LO_DC, c->q.pid, 0, &o) : 0;
    if (!h) {
        attr_free(c->q.pid, a);
        return 0;
    }
    o->w = w;
    o->client = client;
    gobj_attr(h, o, a);
    uint8_t *d = attr_ptr(c->q.pid, a);
    *(uint64_t *)(d + W32K_DC_ATTR_hbrush) = stock[0];          /* WHITE_BRUSH */
    *(uint64_t *)(d + W32K_DC_ATTR_hpen) = stock[7];            /* BLACK_PEN */
    *(uint32_t *)(d + W32K_DC_ATTR_crBackgroundClr) = 0xFFFFFF;
    *(uint32_t *)(d + W32K_DC_ATTR_crForegroundClr) = 0;
    *(uint32_t *)(d + W32K_DC_ATTR_crBrushClr) = 0xFFFFFF;
    *(uint32_t *)(d + W32K_DC_ATTR_iMapMode) = 1;               /* MM_TEXT */
    return h;
}

int gdi_dc_free(struct call *c, uint64_t h)
{
    struct gobj *o = gobj_get(h, LO_DC);
    if (!o || o->pid != c->q.pid)
        return 0;
    gobj_free(h);
    return 1;
}

uint32_t gdi_dc_window(uint64_t h)
{
    struct gobj *o = gobj_get(h, LO_DC);
    return o ? o->w : 0;
}

/* NtGdiGetPixel(hdc, x, y): COLORREF, CLR_INVALID outside */
void nt_gdi_get_pixel(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct target t;
    int32_t x = (int32_t)arg(c, 1), y = (int32_t)arg(c, 2);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    if (!a || target_of(dc, &t)) {
        if (verbose)
            fprintf(stderr, "nnt:   GetPixel: dc %p attr %p window %#x\n", (void *)dc, (void *)a, dc ? dc->w : 0);
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    x += t.ox + vo[0] - wo[0];
    y += t.oy + vo[1] - wo[1];
    if (x < t.clip[0] || y < t.clip[1] || x >= t.clip[2] || y >= t.clip[3]) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    uint32_t p = t.s->px[(size_t)y * (size_t)t.s->width + (size_t)x];
    done_value(c, (p & 0xFF) << 16 | (p & 0xFF00) | (p >> 16 & 0xFF));
}

/* NtGdiGetAppClipBox(hdc, RECT *): the DC's clip, in its coordinates; SIMPLEREGION */
void nt_gdi_get_app_clip_box(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct target t;
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    if (!a || target_of(dc, &t)) {
        done_value(c, 0);               /* ERROR */
        return;
    }
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    int32_t dx = t.ox + vo[0] - wo[0], dy = t.oy + vo[1] - wo[1];
    int32_t r[4] = { t.clip[0] - dx, t.clip[1] - dy, t.clip[2] - dx, t.clip[3] - dy };
    if (r[2] < r[0] || r[3] < r[1])
        memset(r, 0, sizeof r);
    if (poke(c->q.pid, arg(c, 1), r, 16)) {
        done_value(c, 0);
        return;
    }
    done_value(c, r[0] < r[2] && r[1] < r[3] ? 2 /* SIMPLEREGION */ : 1 /* NULLREGION */);
}

/* ---- brushes, objects ---- */

/* NtGdiCreateSolidBrush(color, hbr) */
void nt_gdi_create_solid_brush(struct call *c)
{
    uint32_t a = attr_alloc(c->q.pid, W32K_BRUSH_ATTR_SIZE);
    uint64_t h = a ? make_brush(c->q.pid, (uint32_t)arg(c, 0) & 0xFFFFFF, 0, LO_BRUSH) : 0;
    if (!h) {
        attr_free(c->q.pid, a);
        done_value(c, 0);
        return;
    }
    gobj_attr(h, gobjs[h & 0xFFFF], a);
    *(uint32_t *)(attr_ptr(c->q.pid, a) + W32K_BRUSH_ATTR_lbColor) = (uint32_t)arg(c, 0);
    done_value(c, h);
}

/* NtGdiGetStockObject(i) */
void nt_gdi_get_stock_object(struct call *c)
{
    uint32_t i = (uint32_t)arg(c, 0);
    done_value(c, i < 20 ? stock[i] : 0);
}

/* NtGdiDeleteObjectApp(h): the caller's own (stock objects stay) */
void nt_gdi_delete_object_app(struct call *c)
{
    uint64_t h = arg(c, 0);
    struct gobj *o = gobjs[h & 0xFFFF];
    if (!o || o->pid != c->q.pid || (h & GDI_HANDLE_STOCK) ||
        (uint16_t)(h >> 16) != *(uint16_t *)AREA(GE(h & 0xFFFF) + W32K_GDI_TABLE_ENTRY_FullUnique)) {
        done_value(c, (h & GDI_HANDLE_STOCK) ? 1 : 0);
        return;
    }
    gobj_free(h);
    done_value(c, 1);
}

/* a process gone: its objects, its file */
void gdi_gone(int pid)
{
    for (uint32_t i = 0; i < NGOBJ; i++)
        if (gobjs[i] && gobjs[i]->pid == pid) {
            memset(AREA(GE(i)), 0, W32K_GDI_TABLE_ENTRY_SIZE);
            free(gobjs[i]);
            gobjs[i] = 0;
        }
    struct gp *g = gp_of(pid);
    if (g) {
        munmap(g->view, GDI_FILE_SIZE);
        if (!g->client)
            unlink(g->path);
        memset(g, 0, sizeof *g);
    }
}

/* ---- what the backends show ---- */

/* the pixels of a top-level window (0: none yet) */
const uint32_t *gdi_surface(uint32_t top, int *width, int *height, int *fd, uint32_t *gen)
{
    struct surf *s = surf_of(top, 1);
    if (!s)
        return 0;
    *width = s->width;
    *height = s->height;
    *fd = s->fd;
    *gen = s->gen;
    return s->px;
}

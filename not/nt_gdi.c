/* NOT's win32k (ticket 0084, M4): GDI, as ReactOS's gdi32 expects it.
   gdi32 finds its objects through the GDI handle table in the shared area
   (GDI_TABLE_ENTRY: the owner's pid, the type, UserData), and keeps what
   it changes itself (a DC's brush, colours, origins: DC_ATTR; a brush's
   colour: BRUSH_ATTR) in memory of its own that win32k reads: here one
   file per process ($NOT_WIN32K-gdi-PID), mapped read-write by NOT and the
   client (at NtGdiInit). It batches small commands (PatBlt and kin) in its
   TEB, which win32k runs at the thread's next win32k call
   (gdi_batch_flush, from the dispatcher).

   Pixels: each top-level window has a surface (32 bits a pixel,
   0x00RRGGBB), the size of its window rectangle; a DC on a window draws
   into its top-level's surface at the window's (client's) offset, clipped
   to the window's client area. The backends (w32k_backend.h) show them.

   So far: stock objects, the system colours' brushes, solid brushes,
   window DCs (GetDC, GetDCEx, BeginPaint), PatBlt (batched or not) with
   PATCOPY, BLACKNESS, WHITENESS, GetPixel; fonts (nt_font.c: stock fonts,
   CreateFont, SelectFont, metrics, extents, widths, the face name) and
   text (ExtTextOut, batched or not: alignment, opaque and clipped
   rectangles, background mode, per-character advances); rectangular
   regions and a DC's clip rectangle (ExtSelectClipRgn, IntersectClipRect,
   GetRandomRgn), as DrawText uses them; bitmaps (CreateBitmap,
   CreateCompatibleBitmap, CreateDIBitmap, GetObject), memory DCs and the
   display's DC, BitBlt and StretchBlt with any raster operation,
   StretchDIBits and SetDIBitsToDevice (uncompressed DIBs), monochrome
   conversions as Windows', GetDeviceCaps. */
#define _GNU_SOURCE
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "w32k.h"
#include "w32k_mirror.h"
#include "w32k_backend.h"
#include "nt_font.h"
#include "nt_rgn.h"
#include "nt_print.h"

#define GDI_HANDLE_STOCK 0x00800000u
#define LO_DC 0x00010000u
#define LO_ALTDC 0x00210000u               /* (printer DCs' handles: gdi32 keeps an LDC for them; their objects LO_DC) */
#define LO_BRUSH 0x00100000u
#define LO_PEN 0x00300000u
#define LO_FONT 0x000A0000u
#define LO_REGION 0x00040000u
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
    struct logfont *lf;                 /* fonts: what was asked */
    int clipped;                        /* DCs: a clip rectangle selected (ExtSelectClipRgn) */
    int32_t cliprect[4];                /* (the DC's device coordinates) */
    struct surf *bm;                    /* bitmaps: their pixels (0x00RRGGBB; monochrome ones 0 or 0xFFFFFF) */
    int bpp;                            /* bitmaps: 1 or 32 (what GetObject tells; the pixels are 32 bits) */
    uint64_t hbm;                       /* memory DCs: the bitmap selected (draws into it, not a window) */
    int pen_style, pen_width;           /* pens: PS_* (its low 4 bits), its width (0: 1, cosmetic) */
    int memory;                         /* DCs: a memory DC (CreateCompatibleDC); the display's (OpenDC): neither */
    uint32_t *pat;                      /* pattern brushes: their 8x8 pixels (0x00RRGGBB) */
    int pat_mono;                       /* (a monochrome one: 0 the DC's text colour, 1 its background colour) */
    struct dib *dib;                    /* DIB sections: their bits in the client (bm: NOT's copy, synced) */
    struct rset *rs;                    /* complex regions: their rectangles (RGN_ATTR has the bounding box);
                                           DCs: a complex clip region (device coordinates; cliprect its box) */
    struct dcsave *saves;               /* DCs: SaveDC's, the latest first */
    int arcdir;                         /* DCs: SetArcDirection's (0: AD_COUNTERCLOCKWISE, as 1) */
    int nsaves;
    uint32_t dcx;                       /* window DCs: GetDCEx's flags (0: GetDC's, BeginPaint's: by the style) */
    uint32_t *pe;                       /* palettes: their entries (PALETTEENTRY: R, G, B, flags) */
    int npe;
    uint64_t hpal;                      /* DCs: the palette selected (0: the default) */
    int doomed;                         /* bitmaps: deleted while selected (freed when let go, as Windows) */
    int32_t brush_org[2];               /* DCs: the brush origin, as the batch has it (DC_ATTR's is ahead of it) */
    struct rset *vis;                   /* (GetDCEx's region or update, device coordinates: SelectClipRgn's
                                           NULL does not take it away) */
    struct gpath *path;                 /* DCs: BeginPath's (logical coordinates) */
    struct prdc *prn;                   /* printer DCs: the page and the document (0137) */
};

/* a printer DC (0137): a memory DC whose bitmap is the page, the paper's size at dpi dots an inch; EndPage adds
   the page to the document, EndDoc writes it where gdi32's EndDoc takes it from (prn_path) */
struct prdc {
    int32_t w, h, dpi;
    uint64_t page;                      /* (the page's bitmap: the DC's own, freed with it) */
    struct prdoc *doc;                  /* (StartDoc..EndDoc) */
};

/* ---- paths: BeginPath..EndPath record what LineTo, PolyDraw, Polygon, PolylineTo and Rectangle would draw (logical
   coordinates); FillPath, StrokePath, StrokeAndFillPath, PathToRegion, SelectClipPath use it up ---- */

#define PT_CLOSEFIGURE 1
#define PT_LINETO 2
#define PT_BEZIERTO 4
#define PT_MOVETO 6

struct gpath {
    int open;                           /* (between BeginPath and EndPath) */
    uint32_t n, cap;
    int32_t *pt;                        /* x y pairs */
    uint8_t *ty;                        /* PT_* each */
};

static void path_free(struct gobj *dc)
{
    if (dc->path) {
        free(dc->path->pt);
        free(dc->path->ty);
        free(dc->path);
        dc->path = 0;
    }
}

/* the DC's path being recorded (0: none) */
static struct gpath *path_open(struct gobj *dc)
{
    return dc && dc->path && dc->path->open ? dc->path : 0;
}

static int path_add(struct gpath *p, int32_t x, int32_t y, uint8_t type)
{
    if (p->n == p->cap) {
        uint32_t cap = p->cap ? p->cap * 2 : 64;
        int32_t *pt = cap <= (1u << 22) ? realloc(p->pt, 8 * (size_t)cap) : 0;
        uint8_t *ty = pt ? realloc(p->ty, cap) : 0;
        if (pt)
            p->pt = pt;
        if (!ty)
            return -1;
        p->ty = ty, p->cap = cap;
    }
    p->pt[2 * p->n] = x, p->pt[2 * p->n + 1] = y, p->ty[p->n++] = type;
    return 0;
}

/* a figure going on from cur (the DC's current position): a new one there unless the path's last point is it */
static void path_from(struct gpath *p, const int32_t *cur)
{
    if (!p->n || (p->ty[p->n - 1] & PT_CLOSEFIGURE) || p->pt[2 * p->n - 2] != cur[0] || p->pt[2 * p->n - 1] != cur[1])
        path_add(p, cur[0], cur[1], PT_MOVETO);
}

/* a closed figure of n points */
static void path_polygon(struct gpath *p, const int32_t *q, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        path_add(p, q[2 * i], q[2 * i + 1], i == 0 ? PT_MOVETO : i + 1 == n ? PT_LINETO | PT_CLOSEFIGURE : PT_LINETO);
}

#define DCX_CLIPCHILDREN 0x8u
#define DCX_CLIPSIBLINGS 0x10u
#define DCX_PARENTCLIP 0x20u
#define DCX_EXCLUDERGN 0x40u
#define DCX_INTERSECTRGN 0x80u
#define DCX_EXCLUDEUPDATE 0x100u
#define DCX_INTERSECTUPDATE 0x200u
#define DCX_USESTYLE 0x10000u

/* a DC's state kept by SaveDC: its DC_ATTR (colours, modes, objects, origins), its clip, its bitmap */
struct dcsave {
    struct dcsave *next;
    uint8_t attr[W32K_DC_ATTR_SIZE];
    int clipped;
    int32_t cliprect[4];
    struct rset *rs;
    uint64_t hbm;
};

static void dcsave_free(struct dcsave *d)
{
    if (d) {
        rs_free(d->rs);
        free(d);
    }
}

struct dib;
static void dib_pull(struct gobj *o);
static void dib_free(struct gobj *o);
void gdi_dibs_push(void);
static uint64_t dib_memory(struct gobj *o, uint64_t *size);
static uint32_t mono_of(uint32_t px, uint32_t bg);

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
        if ((uint32_t)i >= w32k_gdi_hw)
            w32k_gdi_hw = (uint32_t)i + 1;  /* (the i386 mirror's: entries above never used) */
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
    uint32_t ht = (uint32_t)(h >> 16) & 0x7F;
    if (!o || (ht != (type >> 16) && !(type == LO_DC && ht == (LO_ALTDC >> 16))) ||
        (uint16_t)(h >> 16) != *(uint16_t *)AREA(GE(i) + W32K_GDI_TABLE_ENTRY_FullUnique))
        return 0;
    if (o->dib)
        dib_pull(o);                    /* (a DIB section: the client's bits first, once a call) */
    return o;
}

/* ---- each process's attribute file ---- */

#define NGPROC 64
static struct gp {
    int pid;
    uint8_t *view;                      /* NOT's */
    uint64_t client;                    /* the client's (0: not yet) */
    uint8_t used[GDI_FILE_SIZE / 64];   /* 64-byte slots */
    uint8_t kind[GDI_FILE_SIZE / 64];   /* (a block's first slot: 1 DC_ATTR, 2 BRUSH_ATTR, 3 RGN_ATTR: a WoW64 process's) */
    uint8_t *file;                      /* (a WoW64 process's: the file itself, i386's layouts; view: NOT's x64 copy, 0203) */
    uint8_t *fsh, *vsh;                 /* (and what each slot held when last converted: only changed ones again) */
    uint32_t hw;                        /* (the slots ever used: below) */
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
    uint8_t kind = n == W32K_DC_ATTR_SIZE ? 1 : n == W32K_BRUSH_ATTR_SIZE ? 2 : n == W32K_RGN_ATTR_SIZE ? 3 : 0;
    if (g && g->file && kind == 1 && W32K32_DC_ATTR_SIZE > n)
        n = W32K32_DC_ATTR_SIZE;        /* (i386's is bigger: its FLOATOBJs) */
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
            if (g->file) {
                memset(g->file + i * 64, 0, k * 64);
                memset(g->fsh + i * 64, 0, k * 64);         /* (its shadows: the file's as it is now; the view's
                                                               none, so the next gdi_wow_out converts it: a slot's
                                                               last object's shadow can equal the new defaults, and
                                                               its i386 copy stayed zero, hbrush 0: FillRect failed) */
                memset(g->vsh + i * 64, 0xFF, k * 64);
                g->kind[i] = kind;
                if (i + 1 > g->hw)
                    g->hw = i + 1;
            }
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
    g->kind[i] = 0;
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

static void bm_free(struct surf *s);

static void gobj_free(uint64_t h)
{
    uint32_t i = (uint32_t)(h & 0xFFFF);
    struct gobj *o = gobjs[i];
    if (!o)
        return;
    attr_free(o->pid, o->attr);
    memset(AREA(GE(i)), 0, W32K_GDI_TABLE_ENTRY_SIZE);
    free(o->lf);
    free(o->pat);
    free(o->pe);
    bm_free(o->bm);
    dib_free(o);
    rs_free(o->rs);
    rs_free(o->vis);
    path_free(o);
    if (o->prn) {
        gobj_free(o->prn->page);
        prdoc_free(o->prn->doc);
        free(o->prn);
    }
    while (o->saves) {
        struct dcsave *d = o->saves;
        o->saves = d->next;
        dcsave_free(d);
    }
    free(o);
    gobjs[i] = 0;
}

/* the file made (NOT's view); the client maps it in nt_w32k.c's attach (gdi_file_path) */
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
    const char *base = getenv("NOT_WIN32K") ? getenv("NOT_WIN32K") : "/run/not-win32k";
    snprintf(g->path, sizeof g->path, "%s-gdi-%d", base, pid);
    int fd = open(g->path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || ftruncate(fd, GDI_FILE_SIZE) < 0) {
        fprintf(stderr, "not: gdi: %s: %s\n", g->path, strerror(errno));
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
    if (w32k_wow(pid)) {                /* (a 32-bit gdi32's: NOT keeps an x64 copy, converted at each call: 0203) */
        uint8_t *v = calloc(1, GDI_FILE_SIZE), *fs = calloc(1, GDI_FILE_SIZE), *vs = calloc(1, GDI_FILE_SIZE);
        if (v && fs && vs)
            g->file = m, g->view = v, g->fsh = fs, g->vsh = vs;
        else
            free(v), free(fs), free(vs);
    }
    return g->path;
}

/* a WoW64 process's attributes: what its gdi32 wrote (i386) into NOT's copy, before its call; after it back */
void gdi_wow_in(int pid)
{
    struct gp *g = gp_of(pid);
    if (!g || !g->file)
        return;
    for (uint32_t i = 1; i < g->hw; i++) {
        const struct mfield *mf = g->kind[i] == 1 ? mf_DC_ATTR : g->kind[i] == 2 ? mf_BRUSH_ATTR : g->kind[i] == 3 ? mf_RGN_ATTR : 0;
        if (!mf)
            continue;
        uint32_t z32 = g->kind[i] == 1 ? W32K32_DC_ATTR_SIZE : g->kind[i] == 2 ? W32K32_BRUSH_ATTR_SIZE : W32K32_RGN_ATTR_SIZE;
        uint32_t z64 = g->kind[i] == 1 ? W32K_DC_ATTR_SIZE : g->kind[i] == 2 ? W32K_BRUSH_ATTR_SIZE : W32K_RGN_ATTR_SIZE;
        if (!memcmp(g->fsh + i * 64, g->file + i * 64, z32))
            continue;                   /* (gdi32 left it: NOT's copy stays, its own changes with it) */
        w32k32_conv_back(mf, g->file + i * 64, g->view + i * 64);
        memcpy(g->fsh + i * 64, g->file + i * 64, z32);
        memcpy(g->vsh + i * 64, g->view + i * 64, z64);
    }
}

void gdi_wow_out(int pid)
{
    struct gp *g = gp_of(pid);
    if (!g || !g->file)
        return;
    for (uint32_t i = 1; i < g->hw; i++) {
        const struct mfield *mf = g->kind[i] == 1 ? mf_DC_ATTR : g->kind[i] == 2 ? mf_BRUSH_ATTR : g->kind[i] == 3 ? mf_RGN_ATTR : 0;
        if (!mf)
            continue;
        uint32_t z32 = g->kind[i] == 1 ? W32K32_DC_ATTR_SIZE : g->kind[i] == 2 ? W32K32_BRUSH_ATTR_SIZE : W32K32_RGN_ATTR_SIZE;
        uint32_t z64 = g->kind[i] == 1 ? W32K_DC_ATTR_SIZE : g->kind[i] == 2 ? W32K_BRUSH_ATTR_SIZE : W32K_RGN_ATTR_SIZE;
        if (!memcmp(g->vsh + i * 64, g->view + i * 64, z64))
            continue;
        w32k32_conv(mf, g->view + i * 64, g->file + i * 64);
        memcpy(g->vsh + i * 64, g->view + i * 64, z64);
        memcpy(g->fsh + i * 64, g->file + i * 64, z32);
    }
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

/* the system colours idx[i] set to rgb[i] (COLORREF): gpsi's tables and the colours' brushes (their handles stay:
   programs keep GetSysColorBrush's). The windows told and repainted: the caller's (win_syscolors_changed) */
void syscolors_set(int n, const int *idx, const uint32_t *rgb)
{
    for (int i = 0; i < n; i++) {
        if (idx[i] < 0 || idx[i] >= 31)
            continue;
        uint32_t k = (uint32_t)idx[i], v = rgb[i] & 0xFFFFFF;
        A32(OFF_SI + W32K_SERVERINFO_argbSystem + 4 * k) = v;
        A32(OFF_SI + W32K_SERVERINFO_argbSystemUnmatched + 4 * k) = v;
        uint64_t hbr = A64(OFF_SI + W32K_SERVERINFO_ahbrSystem + 8 * k);
        struct gobj *g = hbr ? gobjs[hbr & 0xFFFF] : 0;
        if (g && g->type == LO_BRUSH)
            g->color = v;
    }
}

/* ---- the system's objects: stock objects, the system colours' brushes ---- */

static uint64_t stock[21];   /* (20: DEFAULT_BITMAP, a memory DC's first: 1x1 monochrome) */

static uint64_t make_brush(int pid, uint32_t color, int stock_obj, uint32_t type)
{
    struct gobj *o;
    uint64_t h = gobj_new(type, pid, stock_obj, &o);
    if (h)
        o->color = color;
    return h;
}

static void stock_fonts(void);
static uint64_t bitmap_make(int pid, int32_t w, int32_t h, int bpp, int stock_obj);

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
    stock_fonts();
    stock[20] = bitmap_make(0, 1, 1, 1, 1);
    {                                   /* DEFAULT_PALETTE: the 20 static colours */
        static const uint32_t vga[20] = { 0x000000, 0x000080, 0x008000, 0x008080, 0x800000, 0x800080, 0x808000, 0xC0C0C0,
                                          0xC0DCC0, 0xF0CAA6, 0xF0FBFF, 0xA4A0A0, 0x808080, 0x0000FF, 0x00FF00, 0x00FFFF,
                                          0xFF0000, 0xFF00FF, 0xFFFF00, 0xFFFFFF };   /* (as PALETTEENTRY: R low) */
        struct gobj *p;
        stock[15] = gobj_new(LO_PALETTE, 0, 1, &p);
        if (stock[15] && (p->pe = malloc(sizeof vga))) {
            memcpy(p->pe, vga, sizeof vga);
            p->npe = 20;
        }
    }
    for (int i = 0; i < 31; i++)        /* the system colours' brushes (gpsi->ahbrSystem) */
        A64(OFF_SI + W32K_SERVERINFO_ahbrSystem + 8 * (uint32_t)i) =
            make_brush(0, A32(OFF_SI + W32K_SERVERINFO_argbSystem + 4 * (uint32_t)i), 1, LO_BRUSH);
    uint64_t gray = make_brush(0, 0x808080, 1, LO_BRUSH);   /* gpsi->hbrGray: 0x55AA, every other pixel */
    struct gobj *g = gray ? gobjs[gray & 0xFFFF] : 0;
    if (g && (g->pat = malloc(64 * 4))) {
        for (int i = 0; i < 64; i++)
            g->pat[i] = (i / 8 + i % 8) & 1 ? 0xFFFFFF : 0;
        g->pat_mono = 1;
    }
    A64(OFF_SI + W32K_SERVERINFO_hbrGray) = gray ? gray : stock[2];
}

/* ---- surfaces ---- */

struct surf { uint32_t w;               /* its window (top-level) */
              int width, height; uint32_t *px;
              int fd;                   /* the pixels' memory (a memfd: shared with out-of-process backends) */
              uint32_t gen;             /* (a new buffer: a new generation) */
              uint8_t *a; };            /* bitmaps from 32-bit DIBs with alpha: theirs (0: opaque), for AlphaBlend */
#define NSURF 256
static struct surf surfs[NSURF];

static void bm_free(struct surf *s)
{
    if (s) {
        free(s->a);
        free(s->px);
        free(s);
    }
}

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
        if (!p || OFF(p) == desk || OFF(p) < OFF_DESK || OFF(p) >= W32K_SIZE - W32K_WND_SIZE)
            return w;
        w = OFF(p);
    }
    return w;
}

/* a surface's pixels: shared memory (memfd; a file unlinked in $NOT_WIN32K's directory if not), zeroed */
static uint32_t *surf_mem(int width, int height, int *fd)
{
    size_t n = (size_t)width * (size_t)height * 4;
    int f = memfd_create("not-surface", MFD_CLOEXEC);
    if (f < 0) {
        if (verbose)
            fprintf(stderr, "not:   memfd_create: %s\n", strerror(errno));
        char p[300];
        snprintf(p, sizeof p, "%s-surface-XXXXXX", getenv("NOT_WIN32K") ? getenv("NOT_WIN32K") : "/run/not-win32k");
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

static struct gobj *dc_bitmap(struct gobj *dc);

static int target_of(struct gobj *dc, struct target *t)
{
    struct gobj *bm = dc->memory ? dc_bitmap(dc) : 0;
    if (bm) {                           /* (a memory DC: its bitmap, whole, less its clip rectangle) */
        memset(t, 0, sizeof *t);
        t->s = bm->bm;
        t->clip[2] = bm->bm->width, t->clip[3] = bm->bm->height;
        if (dc->clipped) {
            for (int i = 0; i < 2; i++)
                if (dc->cliprect[i] > t->clip[i])
                    t->clip[i] = dc->cliprect[i];
            for (int i = 2; i < 4; i++)
                if (dc->cliprect[i] < t->clip[i])
                    t->clip[i] = dc->cliprect[i];
            if (t->clip[2] < t->clip[0])
                t->clip[2] = t->clip[0];
            if (t->clip[3] < t->clip[1])
                t->clip[3] = t->clip[1];
        }
        return 0;
    }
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
    if ((dc->dcx & DCX_PARENTCLIP) && dc->w != top)     /* (its parent's client area: below) */
        t->clip[0] = t->clip[1] = -(1 << 30), t->clip[2] = t->clip[3] = 1 << 30;
    for (uint32_t p = dc->w, n = 0; p != top && n < 64; n++) {   /* (within its parents' client areas) */
        uint64_t pp = A64(p + W32K_WND_spwndParent);
        if (!pp)
            break;
        p = OFF(pp);
        int32_t *pc = rc(p, 1), c[4] = { pc[0] - tr[0], pc[1] - tr[1], pc[2] - tr[0], pc[3] - tr[1] };
        if (p == top && !c[0] && !c[1] && c[2] == tr[2] - tr[0])
            break;
        for (int i = 0; i < 2; i++)
            if (c[i] > t->clip[i])
                t->clip[i] = c[i];
        for (int i = 2; i < 4; i++)
            if (c[i] < t->clip[i])
                t->clip[i] = c[i];
    }
    if (t->clip[2] < t->clip[0])
        t->clip[2] = t->clip[0];
    if (t->clip[3] < t->clip[1])
        t->clip[3] = t->clip[1];
    if (dc->vis) {                      /* (GetDCEx's region: its box here, the rest by the guard) */
        int32_t b[4];
        rs_box(dc->vis, b);
        int32_t c[4] = { t->ox + b[0], t->oy + b[1], t->ox + b[2], t->oy + b[3] };
        for (int i = 0; i < 2; i++)
            if (c[i] > t->clip[i])
                t->clip[i] = c[i];
        for (int i = 2; i < 4; i++)
            if (c[i] < t->clip[i])
                t->clip[i] = c[i];
        if (t->clip[2] < t->clip[0])
            t->clip[2] = t->clip[0];
        if (t->clip[3] < t->clip[1])
            t->clip[3] = t->clip[1];
    }
    if (dc->clipped) {                  /* (its clip region's box; a complex one's rest by the guard) */
        int32_t c[4] = { t->ox + dc->cliprect[0], t->oy + dc->cliprect[1], t->ox + dc->cliprect[2], t->oy + dc->cliprect[3] };
        for (int i = 0; i < 2; i++)
            if (c[i] > t->clip[i])
                t->clip[i] = c[i];
        for (int i = 2; i < 4; i++)
            if (c[i] < t->clip[i])
                t->clip[i] = c[i];
        if (t->clip[2] < t->clip[0])
            t->clip[2] = t->clip[0];
        if (t->clip[3] < t->clip[1])
            t->clip[3] = t->clip[1];
    }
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

/* ---- WS_CLIPCHILDREN, WS_CLIPSIBLINGS: a window and its children share their top-level window's surface;
   what a DC must not draw over (its visible children's rectangles, and its visible siblings' above it) is
   kept aside before a drawing and put back after (every drawing is within the target's clip rectangle) ---- */

#define WS_VISIBLE_ 0x10000000u
#define WS_CLIPCHILDREN_ 0x02000000u
#define WS_CLIPSIBLINGS_ 0x04000000u
#define NGUARD 256

struct guard { struct surf *s; int n; int32_t r[NGUARD][4]; uint32_t *px[NGUARD]; };

static int guard_rect(struct guard *g, const struct target *t, const int32_t *in)
{
    int32_t a[4] = { in[0], in[1], in[2], in[3] };
    if (g->n >= NGUARD)
        return 0;
    for (int i = 0; i < 2; i++)
        if (a[i] < t->clip[i])
            a[i] = t->clip[i];
    for (int i = 2; i < 4; i++)
        if (a[i] > t->clip[i])
            a[i] = t->clip[i];
    if (a[0] >= a[2] || a[1] >= a[3])
        return 0;
    size_t rw = (size_t)(a[2] - a[0]);
    uint32_t *px = malloc(rw * (size_t)(a[3] - a[1]) * 4);
    if (!px)
        return -1;
    for (int32_t y = a[1]; y < a[3]; y++)
        memcpy(px + (size_t)(y - a[1]) * rw, t->s->px + (size_t)y * (size_t)t->s->width + (size_t)a[0], rw * 4);
    memcpy(g->r[g->n], a, 16);
    g->px[g->n++] = px;
    return 0;
}

static int guard_add(struct guard *g, const struct target *t, uint32_t w, const int32_t *tr)
{
    if (!(A32(w + W32K_WND_style) & WS_VISIBLE_))
        return 0;
    int32_t *r = rc(w, 0), a[4] = { r[0] - tr[0], r[1] - tr[1], r[2] - tr[0], r[3] - tr[1] };
    return guard_rect(g, t, a);
}

static void guard_on(struct gobj *dc, struct guard *g)
{
    struct target t;
    g->n = 0;
    g->s = 0;
    if (target_of(dc, &t))
        return;
    g->s = t.s;
    if ((dc->clipped && dc->rs) || dc->vis) {   /* (a complex clip or GetDCEx region: the rest of the box aside) */
        struct rset *in = dc->clipped && dc->rs ? rs_copy(dc->rs) : rs_copy(dc->vis), *box = rs_rect(t.clip), *out = 0;
        if (in && dc->vis && dc->clipped && dc->rs) {
            struct rset *both = rs_combine(in, dc->vis, RS_AND);
            rs_free(in);
            in = both;
        }
        if (in && box) {
            rs_offset(in, t.ox, t.oy);
            out = rs_combine(box, in, RS_DIFF);
        }
        for (int i = 0; out && i < out->n; i++)
            guard_rect(g, &t, out->r[i]);
        rs_free(in);
        rs_free(box);
        rs_free(out);
    }
    if (dc->memory || !dc->w || !t.top)
        return;
    int32_t *tr = rc(t.top, 0);
    uint32_t w = dc->w, style = A32(w + W32K_WND_style), x = dc->dcx;
    /* (GetDCEx: its flags, or with DCX_USESTYLE the style's too; GetDC, BeginPaint: the style's) */
    int children = x ? (x & DCX_CLIPCHILDREN) || ((x & DCX_USESTYLE) && (style & WS_CLIPCHILDREN_)) : (style & WS_CLIPCHILDREN_) != 0;
    int siblings = x ? (x & DCX_CLIPSIBLINGS) || ((x & DCX_USESTYLE) && (style & WS_CLIPSIBLINGS_)) : (style & WS_CLIPSIBLINGS_) != 0;
    if (x & DCX_PARENTCLIP)
        children = siblings = 0;
    /* (WS_EX_TRANSPARENT ones are not clipped out, children or siblings: drawn over, as win32k's visible
       regions; msconfig's group boxes) */
    if (children)
        for (uint64_t ch = A64(w + W32K_WND_spwndChild); ch; ch = A64(OFF(ch) + W32K_WND_spwndNext))
            if (!(A32(OFF(ch) + W32K_WND_ExStyle) & 0x20u /* WS_EX_TRANSPARENT */))
                guard_add(g, &t, OFF(ch), tr);
    /* (the siblings before it, above it; and so its ancestors' with WS_CLIPSIBLINGS, up to the top-level one) */
    for (uint32_t a = w, n = 0; a != t.top && n < 64; n++) {
        uint64_t p = A64(a + W32K_WND_spwndParent);
        if (!p)
            break;
        if (a == w ? siblings : (A32(a + W32K_WND_style) & WS_CLIPSIBLINGS_) != 0)
            for (uint64_t sb = A64(OFF(p) + W32K_WND_spwndChild); sb && OFF(sb) != a; sb = A64(OFF(sb) + W32K_WND_spwndNext))
                if (!(A32(OFF(sb) + W32K_WND_ExStyle) & 0x20u /* WS_EX_TRANSPARENT */))
                    guard_add(g, &t, OFF(sb), tr);
        a = OFF(p);
    }
}

static void guard_off(struct guard *g)
{
    for (int i = 0; i < g->n; i++) {
        int32_t *a = g->r[i];
        size_t rw = (size_t)(a[2] - a[0]);
        if (g->s && g->s->px && a[2] <= g->s->width && a[3] <= g->s->height)
            for (int32_t y = a[1]; y < a[3]; y++)
                memcpy(g->s->px + (size_t)y * (size_t)g->s->width + (size_t)a[0], g->px[i] + (size_t)(y - a[1]) * rw, rw * 4);
        free(g->px[i]);
    }
    g->n = 0;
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

static uint32_t rop3(uint8_t r, uint32_t p, uint32_t s, uint32_t d);

/* a pattern brush's pixel at a point of the surface (as the pattern repeats from its corner), in a DC's colours */
struct pattern { const uint32_t *px; uint32_t fg, bg; int mono; int32_t ox, oy; };   /* (ox, oy: the brush origin) */

static int pattern_of(uint64_t hbr, struct gobj *dc, struct pattern *p)
{
    struct gobj *b = hbr != stock[18] ? gobj_get(hbr, LO_BRUSH) : 0;
    if (!b || !b->pat)
        return 0;
    uint8_t *a = attr_ptr(dc->pid, dc->attr);
    p->px = b->pat;
    p->mono = b->pat_mono;
    p->fg = a ? to_px(*(uint32_t *)(a + W32K_DC_ATTR_crForegroundClr)) : 0;
    p->bg = a ? to_px(*(uint32_t *)(a + W32K_DC_ATTR_crBackgroundClr)) : 0xFFFFFF;
    p->ox = dc->brush_org[0];
    p->oy = dc->brush_org[1];
    return 1;
}

static inline uint32_t pattern_at(const struct pattern *p, int32_t x, int32_t y)
{
    uint32_t v = p->px[((y - p->oy) & 7) * 8 + ((x - p->ox) & 7)];
    return p->mono ? (v ? p->bg : p->fg) : v;
}

static int pat_blt_in(struct gobj *dc, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rop, uint64_t hbr,
                      uint32_t dc_brush, int32_t vx, int32_t vy)
{
    struct target t;
    if (target_of(dc, &t))
        return 0;
    if (verbose)
        fprintf(stderr, "not:   PatBlt w %#x %d,%d %dx%d rop %#x brush %#llx (vp %d,%d at %d,%d clip %d,%d-%d,%d)\n", dc->w, x, y, w, h, rop,
                (unsigned long long)hbr, vx, vy, t.ox, t.oy, t.clip[0], t.clip[1], t.clip[2], t.clip[3]);
    uint32_t color;
    struct pattern pt;
    int patterned = (rop != BLACKNESS && rop != WHITENESS) && pattern_of(hbr, dc, &pt);
    if (rop == PATCOPY && !patterned) {     /* (a pattern's PATCOPY too pixel by pixel, below) */
        color = brush_color(hbr, dc_brush);
        if (color == ~0u)
            return 1;                   /* (a null brush paints nothing) */
    } else if (rop == BLACKNESS)
        color = 0;
    else if (rop == WHITENESS)
        color = 0xFFFFFF;
    else {                              /* (any other: the pattern and the destination, bit by bit) */
        uint32_t b = brush_color(hbr, dc_brush), pc = b == ~0u ? 0 : to_px(b);
        uint8_t r = (uint8_t)(rop >> 16);
        if (b == ~0u && !patterned && (r == 0xF0 || r == 0x0F))
            return 1;                   /* (a null brush: nothing) */
        if (w < 0)
            x += w, w = -w;
        if (h < 0)
            y += h, h = -h;
        int32_t x0 = t.ox + vx + x, y0 = t.oy + vy + y, x1 = x0 + w, y1 = y0 + h;
        if (x0 < t.clip[0]) x0 = t.clip[0];
        if (y0 < t.clip[1]) y0 = t.clip[1];
        if (x1 > t.clip[2]) x1 = t.clip[2];
        if (y1 > t.clip[3]) y1 = t.clip[3];
        for (int32_t yy = y0; yy < y1; yy++)
            for (int32_t xx = x0; xx < x1; xx++) {
                uint32_t *d = &t.s->px[(size_t)yy * (size_t)t.s->width + (size_t)xx];
                *d = rop3(r, patterned ? pattern_at(&pt, xx, yy) : pc, 0, *d & 0xFFFFFF);
            }
        int32_t dm[4] = { x0, y0, x1, y1 };
        if (x0 < x1 && y0 < y1)
            display_damage(t.top, dm);
        return 1;
    }
    t.ox += vx;
    t.oy += vy;
    fill(&t, x, y, w, h, to_px(color));
    return 1;
}

static int pat_blt(struct gobj *dc, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rop, uint64_t hbr,
                   uint32_t dc_brush, int32_t vx, int32_t vy)
{
    struct guard g;
    guard_on(dc, &g);
    int r = pat_blt_in(dc, x, y, w, h, rop, hbr, dc_brush, vx, vy);
    guard_off(&g);
    return r;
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

/* PaintDesktop: the desktop's background colour (COLOR_BACKGROUND's brush) over all the DC shows; no wallpaper */
int gdi_paint_desktop(uint64_t hdc)
{
    struct gobj *dc = gobj_get(hdc, LO_DC);
    if (!dc)
        return 0;
    uint64_t hbr = A64(OFF_SI + W32K_SERVERINFO_ahbrSystem + 8 * 1);
    return pat_blt(dc, -(1 << 20), -(1 << 20), 1 << 21, 1 << 21, PATCOPY, hbr, 0, 0, 0);
}

/* ---- fonts and text ---- */

static const struct logfont *lf_of(uint64_t hfont)
{
    struct gobj *o = gobj_get(hfont, LO_FONT);
    if (!o || !o->lf)
        o = gobj_get(stock[13], LO_FONT);      /* (none, or not a font: the system font) */
    return o ? o->lf : 0;
}

static struct font *font_of(uint64_t hfont)
{
    const struct logfont *lf = lf_of(hfont);
    struct font *f = lf ? font_realize(lf) : 0;
    if (!f && lf && lf != lf_of(stock[13]))
        f = font_realize(lf_of(stock[13]));
    return f;
}

static uint64_t make_font(int pid, const struct logfont *lf, int stock_obj)
{
    struct gobj *o;
    struct logfont *copy = malloc(sizeof *copy);
    uint64_t h = copy ? gobj_new(LO_FONT, pid, stock_obj, &o) : 0;
    if (!h) {
        free(copy);
        return 0;
    }
    *copy = *lf;
    o->lf = copy;
    return h;
}

static void lf_name(struct logfont *lf, const char *name)
{
    memset(lf->face, 0, sizeof lf->face);
    for (int i = 0; name[i] && i < 31; i++)
        lf->face[i] = (uint16_t)name[i];
}

static void stock_fonts(void)
{
    static const struct { int i; int32_t height, weight; uint8_t pitch; const char *face; } sf[] = {
        { 10, 12, 400, 1, "Terminal" },         /* OEM_FIXED_FONT */
        { 11, 12, 400, 1, "Courier" },          /* ANSI_FIXED_FONT */
        { 12, 12, 400, 2, "MS Sans Serif" },    /* ANSI_VAR_FONT */
        { 13, 16, 700, 2, "System" },           /* SYSTEM_FONT */
        { 14, 16, 700, 2, "System" },           /* DEVICE_DEFAULT_FONT */
        { 16, 15, 400, 1, "Fixedsys" },         /* SYSTEM_FIXED_FONT */
        { 17, -11, 400, 2, "MS Shell Dlg" },    /* DEFAULT_GUI_FONT */
    };
    for (size_t k = 0; k < sizeof sf / sizeof sf[0]; k++) {
        struct logfont lf = { 0 };
        lf.height = sf[k].height, lf.weight = sf[k].weight, lf.pitch_family = sf[k].pitch;
        lf_name(&lf, sf[k].face);
        stock[sf[k].i] = make_font(0, &lf, 1);
    }
}

/* the realised font of a logical one (gdi_text: for nt_win.c's non-client painting, nt_w32k.c's system font) */
struct font *gdi_font(uint64_t hfont)
{
    return font_of(hfont);
}

uint64_t gdi_stock(int i)
{
    return i >= 0 && i < 20 ? stock[i] : 0;
}

/* a UTF-16 string's next character (surrogate pairs joined) */
static uint32_t next_char(const uint16_t *s, int n, int *i)
{
    uint32_t c = s[(*i)++];
    if (c >= 0xD800 && c < 0xDC00 && *i < n && s[*i] >= 0xDC00 && s[*i] < 0xE000)
        c = 0x10000 + ((c - 0xD800) << 10) + (s[(*i)++] - 0xDC00);
    return c;
}

/* the next character (a surrogate pair: one), or with idx the next glyph index (FONT_GLYPH_INDEX'd) */
static uint32_t next_ch(const uint16_t *s, int n, int *i, int idx)
{
    return idx ? FONT_GLYPH_INDEX | s[(*i)++] : next_char(s, n, i);
}

static int32_t text_width_i(struct font *f, const uint16_t *s, int n, int32_t extra, int idx)
{
    int32_t w = 0;
    for (int i = 0; i < n;)
        w += font_advance(f, next_ch(s, n, &i, idx)) + extra;
    return w;
}

static int32_t text_width(struct font *f, const uint16_t *s, int n, int32_t extra)
{
    return text_width_i(f, s, n, extra, 0);
}

struct text {
    int32_t x, y;
    uint32_t options;                   /* ETO_* */
    int32_t rect[4];
    int has_rect;
    const uint16_t *s;
    int n;
    const int32_t *dx;                  /* (0: the font's advances) */
    uint32_t fg, bg;                    /* COLORREFs */
    int bk_opaque;
    uint64_t hfont;
    uint32_t align;                     /* TA_* */
    int32_t vx, vy;                     /* the viewport's origin less the window's */
    int32_t extra;                      /* SetTextCharacterExtra's */
};

#define ETO_OPAQUE 2u
#define ETO_CLIPPED 4u
#define ETO_PDY 0x2000u

/* (hard: no blending, half covered or more drawn: a monochrome bitmap's text, whose pixels are 0 or 0xFFFFFF) */
static void blend(struct target *t, int32_t sx, int32_t sy, const uint8_t *bits, int w, int h, uint32_t px, int hard)
{
    uint32_t fr = px >> 16 & 0xFF, fg = px >> 8 & 0xFF, fb = px & 0xFF;
    for (int yy = 0; yy < h; yy++) {
        int32_t y = sy + yy;
        if (y < t->clip[1] || y >= t->clip[3])
            continue;
        for (int xx = 0; xx < w; xx++) {
            int32_t x = sx + xx;
            uint32_t a = bits[yy * w + xx];
            if (!a || x < t->clip[0] || x >= t->clip[2] || (hard && a < 128))
                continue;
            uint32_t *d = &t->s->px[(size_t)y * (size_t)t->s->width + (size_t)x];
            if (a == 255 || hard) {
                *d = px;
                continue;
            }
            uint32_t dr = *d >> 16 & 0xFF, dg = *d >> 8 & 0xFF, db = *d & 0xFF;
            dr = (fr * a + dr * (255 - a) + 127) / 255;
            dg = (fg * a + dg * (255 - a) + 127) / 255;
            db = (fb * a + db * (255 - a) + 127) / 255;
            *d = dr << 16 | dg << 8 | db;
        }
    }
}

/* ExtTextOut: the rectangle (opaque), the text's background (opaque mode), the glyphs */
static int text_out_in(struct gobj *dc, struct text *tx)
{
    struct target t;
    if (target_of(dc, &t))
        return 0;
    t.ox += tx->vx;
    t.oy += tx->vy;
    if (verbose)
        fprintf(stderr, "not:   TextOut w %#x %d,%d n %d opts %#x rect %d,%d-%d,%d fg %#x bg %#x opaque %d align %#x font %#llx\n",
                dc->w, tx->x, tx->y, tx->n, tx->options, tx->rect[0], tx->rect[1], tx->rect[2], tx->rect[3], tx->fg, tx->bg,
                tx->bk_opaque, tx->align, (unsigned long long)tx->hfont);
    if (tx->has_rect && (tx->options & ETO_OPAQUE))
        fill(&t, tx->rect[0], tx->rect[1], tx->rect[2] - tx->rect[0], tx->rect[3] - tx->rect[1], to_px(tx->bg));
    if (tx->has_rect && (tx->options & ETO_CLIPPED)) {
        int32_t c[4] = { t.ox + tx->rect[0], t.oy + tx->rect[1], t.ox + tx->rect[2], t.oy + tx->rect[3] };
        for (int i = 0; i < 2; i++)
            if (c[i] > t.clip[i])
                t.clip[i] = c[i];
        for (int i = 2; i < 4; i++)
            if (c[i] < t.clip[i])
                t.clip[i] = c[i];
        if (t.clip[0] >= t.clip[2] || t.clip[1] >= t.clip[3])
            return 1;
    }
    if (!tx->n)
        return 1;
    struct font *f = font_of(tx->hfont);
    if (!f) {
        static int said;
        if (!said++)
            fprintf(stderr, "not: text: no fonts (ReactOS/Fonts): text not drawn\n");
        return 1;
    }
    const struct textmetric *tm = font_metrics(f);
    int32_t width = 0;
    int idx = (tx->options & 0x10) != 0;   /* ETO_GLYPH_INDEX: Uniscribe's glyphs */
    if (tx->dx) {
        int step = (tx->options & ETO_PDY) ? 2 : 1;
        for (int i = 0, k = 0; i < tx->n; k++) {
            next_ch(tx->s, tx->n, &i, idx);
            width += tx->dx[k * step];
        }
    } else
        width = text_width_i(f, tx->s, tx->n, tx->extra, idx);
    int32_t x = tx->x, base;
    if ((tx->align & 6) == 6)           /* TA_CENTER */
        x -= width / 2;
    else if (tx->align & 2)             /* TA_RIGHT */
        x -= width;
    if ((tx->align & 24) == 24)         /* TA_BASELINE */
        base = tx->y;
    else if (tx->align & 8)             /* TA_BOTTOM */
        base = tx->y - tm->descent;
    else
        base = tx->y + tm->ascent;
    if (tx->bk_opaque)
        fill(&t, x, base - tm->ascent, width, tm->height, to_px(tx->bg));
    uint32_t px = to_px(tx->fg);
    struct gobj *tbm = dc->memory ? dc_bitmap(dc) : 0;
    int hard = tbm && tbm->bpp == 1;    /* (a monochrome bitmap: the text colour 1 if it is the background's, else 0) */
    if (hard)
        px = mono_of(px, to_px(tx->bg));
    int32_t pen = x;
    for (int i = 0, k = 0; i < tx->n; k++) {
        uint32_t ch = next_ch(tx->s, tx->n, &i, idx);
        int w, h, gx, gy;
        const uint8_t *bits = font_glyph(f, ch, &w, &h, &gx, &gy);
        if (bits)
            blend(&t, t.ox + pen + gx, t.oy + base + gy, bits, w, h, px, hard);
        pen += tx->dx ? tx->dx[k * ((tx->options & ETO_PDY) ? 2 : 1)] : font_advance(f, ch) + tx->extra;
    }
    if (tm->underlined || tm->struck_out) {
        int pos, size;
        font_underline(f, &pos, &size);
        if (tm->underlined)
            fill(&t, x, base + pos, width, size, px);
        if (tm->struck_out)
            fill(&t, x, base - tm->ascent / 3, width, size, px);
    }
    int32_t d[4] = { t.ox + x - 2, t.oy + base - tm->ascent, t.ox + x + width + 4, t.oy + base + tm->descent };
    for (int i = 0; i < 2; i++)
        if (d[i] < t.clip[i])
            d[i] = t.clip[i];
    for (int i = 2; i < 4; i++)
        if (d[i] > t.clip[i])
            d[i] = t.clip[i];
    if (d[0] < d[2] && d[1] < d[3])
        display_damage(t.top, d);
    return 1;
}

static int text_out(struct gobj *dc, struct text *tx)
{
    struct guard g;
    guard_on(dc, &g);
    int r = text_out_in(dc, tx);
    guard_off(&g);
    return r;
}

static void batch_text_out(struct gobj *dc, const uint8_t *p, uint32_t size)
{
    struct text tx = { 0 };
    uint32_t n = *(const uint32_t *)(p + W32K_GDIBSTEXTOUT_cbCount), dxsize = *(const uint32_t *)(p + W32K_GDIBSTEXTOUT_Size);
    if (W32K_GDIBSTEXTOUT_String + (size_t)dxsize + (size_t)n * 2 > size)
        return;
    const int32_t *vo = (const int32_t *)(p + W32K_GDIBSTEXTOUT_ptlViewportOrg);
    tx.x = *(const int32_t *)(p + W32K_GDIBSTEXTOUT_x);
    tx.y = *(const int32_t *)(p + W32K_GDIBSTEXTOUT_y);
    tx.options = *(const uint32_t *)(p + W32K_GDIBSTEXTOUT_Options);
    tx.has_rect = !(tx.options & 0x80000000u);      /* (GDIBS_NORECT) */
    tx.options &= ~0x80000000u;
    if (tx.has_rect)
        memcpy(tx.rect, p + W32K_GDIBSTEXTOUT_Rect, 16);
    tx.dx = dxsize ? (const int32_t *)(p + W32K_GDIBSTEXTOUT_Buffer) : 0;
    tx.s = (const uint16_t *)(p + W32K_GDIBSTEXTOUT_String + dxsize);
    tx.n = (int)n;
    tx.fg = *(const uint32_t *)(p + W32K_GDIBSTEXTOUT_crForegroundClr);
    tx.bg = *(const uint32_t *)(p + W32K_GDIBSTEXTOUT_crBackgroundClr);
    tx.bk_opaque = *(const int32_t *)(p + W32K_GDIBSTEXTOUT_lBkMode) == 2;
    tx.hfont = *(const uint64_t *)(p + W32K_GDIBSTEXTOUT_hlfntNew);
    tx.align = *(const uint32_t *)(p + W32K_GDIBSTEXTOUT_flTextAlign);
    tx.vx = vo[0], tx.vy = vo[1];
    if (traced("text")) {               /* (NOT_TRACE=text: batched text too) */
        char line[600];
        size_t o = (size_t)snprintf(line, sizeof line, "not: batch text opt %#x n %u dx %u:", tx.options, n, dxsize);
        for (uint32_t i = 0; i < n && i < 40 && o < sizeof line - 8; i++)
            o += (size_t)snprintf(line + o, sizeof line - o, " %x", tx.s[i]);
        fprintf(stderr, "%s\n", line);
    }
    text_out(dc, &tx);
}

/* a DC and its attributes, for the text calls; 0: not a DC of the caller's */
static uint8_t *dc_attr(struct call *c, uint64_t h, struct gobj **dcp)
{
    struct gobj *dc = gobj_get(h, LO_DC);
    *dcp = dc;
    return dc ? attr_ptr(dc->pid, dc->attr) : 0;
}

/* NtGdiExtTextOutW(hdc, x, y, options, RECT *, WCHAR *, count, INT *dx, codepage) */
void nt_gdi_ext_text_out_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    int32_t n = (int32_t)arg(c, 6);
    if (!a || n < 0 || n > 0x10000) {
        done_value(c, 0);
        return;
    }
    struct text tx = { 0 };
    tx.x = (int32_t)arg(c, 1), tx.y = (int32_t)arg(c, 2);
    tx.options = (uint32_t)arg(c, 3);
    if (arg(c, 4)) {
        if (peek(c->q.pid, arg(c, 4), tx.rect, 16)) {
            done_value(c, 0);
            return;
        }
        tx.has_rect = 1;
    }
    uint16_t *s = n ? malloc((size_t)n * 2) : 0;
    int step = (tx.options & ETO_PDY) ? 2 : 1;
    int32_t *dx = n && arg(c, 7) ? malloc((size_t)n * 4 * (size_t)step) : 0;
    if ((n && !s) || (n && arg(c, 5) && peek(c->q.pid, arg(c, 5), s, (size_t)n * 2)) ||
        (dx && peek(c->q.pid, arg(c, 7), dx, (size_t)n * 4 * (size_t)step)) || (n && !arg(c, 5))) {
        free(s);
        free(dx);
        done_value(c, 0);
        return;
    }
    if (traced("text")) {               /* (NOT_TRACE=text: each ExtTextOutW's characters, as code points, 0154) */
        char line[600];
        size_t o = (size_t)snprintf(line, sizeof line, "not: %d/%d text dc %#llx opt %#x n %d:", c->q.pid, c->q.tid,
                                    (unsigned long long)arg(c, 0), (uint32_t)arg(c, 3), n);
        for (int i = 0; i < n && i < 40 && o < sizeof line - 8; i++)
            o += (size_t)snprintf(line + o, sizeof line - o, " %x", s[i]);
        fprintf(stderr, "%s\n", line);
    }
    tx.s = s, tx.n = n, tx.dx = dx;
    tx.fg = *(uint32_t *)(a + W32K_DC_ATTR_crForegroundClr);
    tx.bg = *(uint32_t *)(a + W32K_DC_ATTR_crBackgroundClr);
    tx.bk_opaque = *(int32_t *)(a + W32K_DC_ATTR_lBkMode) == 2;
    tx.hfont = *(uint64_t *)(a + W32K_DC_ATTR_hlfntNew);
    tx.align = *(uint32_t *)(a + W32K_DC_ATTR_lTextAlign);
    tx.extra = *(int32_t *)(a + W32K_DC_ATTR_lTextExtra);
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    tx.vx = vo[0] - wo[0], tx.vy = vo[1] - wo[1];
    int32_t *cp = (int32_t *)(a + W32K_DC_ATTR_ptlCurrent);
    if (tx.align & 1) {                 /* TA_UPDATECP: from the current position, which moves on */
        tx.x = cp[0], tx.y = cp[1];
        struct font *f = font_of(tx.hfont);
        if (f && !(tx.align & 6))
            cp[0] += text_width(f, s, n, tx.extra);
    }
    int r = text_out(dc, &tx);
    free(s);
    free(dx);
    done_value(c, (uint64_t)r);
}

/* NtGdiHfontCreate(ENUMLOGFONTEXDVW *, size, type, flags, client data) */
void nt_gdi_hfont_create(struct call *c)
{
    uint8_t b[W32K_LOGFONTW_SIZE];
    struct logfont lf = { 0 };
    if (!arg(c, 0) || peek(c->q.pid, arg(c, 0), b, sizeof b)) {
        done_value(c, 0);
        return;
    }
    memcpy(&lf, b, 20);                 /* height, width, escapement, orientation, weight */
    memcpy(&lf.italic, b + 20, 8);
    memcpy(lf.face, b + 28, 64);
    lf.face[31] = 0;
    for (int i = 0, end = 0; i < 32; i++)       /* (after the name's end: zeros, so equal fonts compare equal) */
        if (end || !lf.face[i])
            end = 1, lf.face[i] = 0;
    done_value(c, make_font(c->q.pid, &lf, 0));
}

/* NtGdiSelectFont(hdc, hfont): the one it had */
void nt_gdi_select_font(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    if (!a || !gobj_get(arg(c, 1), LO_FONT)) {
        done_value(c, 0);
        return;
    }
    uint64_t old = *(uint64_t *)(a + W32K_DC_ATTR_hlfntNew);
    *(uint64_t *)(a + W32K_DC_ATTR_hlfntNew) = arg(c, 1);
    done_value(c, old);
}

static void tm_put(struct font *f, uint8_t *o)
{
    const struct textmetric *t = font_metrics(f);
    memset(o, 0, W32K_TMW_INTERNAL_SIZE);
    int32_t v[11] = { t->height, t->ascent, t->descent, t->internal_leading, t->external_leading, t->ave_char_width,
                      t->max_char_width, t->weight, 0, t->digitized_aspect, t->digitized_aspect };
    memcpy(o + W32K_TEXTMETRICW_tmHeight, v, sizeof v);
    uint16_t ch[4] = { t->first_char, t->last_char, t->default_char, t->break_char };
    memcpy(o + W32K_TEXTMETRICW_tmFirstChar, ch, sizeof ch);
    o[W32K_TEXTMETRICW_tmItalic] = t->italic;
    o[W32K_TEXTMETRICW_tmUnderlined] = t->underlined;
    o[W32K_TEXTMETRICW_tmStruckOut] = t->struck_out;
    o[W32K_TEXTMETRICW_tmPitchAndFamily] = t->pitch_and_family;
    o[W32K_TEXTMETRICW_tmCharSet] = t->char_set;
    uint8_t *d = o + W32K_TMW_INTERNAL_Diff;    /* TMDIFF: cjotma, then the first, last, default, break as bytes */
    d[4] = 0x20, d[5] = 0xFF, d[6] = 0x1F, d[7] = 0x20;
}

/* gpsi's system font (user32's dialog units): its metrics, its average width */
void gdi_system_font_info(uint8_t *tm60, int32_t *cx, int32_t *cy)
{
    struct font *f = font_of(stock[13]);
    if (!f)
        return;
    uint8_t o[W32K_TMW_INTERNAL_SIZE];
    tm_put(f, o);
    memcpy(tm60, o, W32K_TEXTMETRICW_SIZE);
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    int32_t w = 0;
    for (int i = 0; abc[i]; i++)
        w += font_advance(f, (uint8_t)abc[i]);
    *cx = (w / 26 + 1) / 2;
    *cy = font_metrics(f)->height;
}

/* NtGdiGetFontFamilyInfo(hdc, LOGFONTW *, FONTFAMILYINFO *, LONG *count): the families there (lfFaceName empty:
   all, else that one; lfCharSet DEFAULT_CHARSET or theirs), one entry each, as many as *count; *count: how many there
   are, the result how many were given (-1: bad arguments). FONTFAMILYINFO (x64): ENUMLOGFONTEXW (LOGFONTW, full
   name, style, script) at 0, NEWTEXTMETRICEXW at 348 (TEXTMETRICW, ntmFlags, ntmSizeEM, ntmCellHeight, ntmAvgWidth,
   FONTSIGNATURE), FontType at 448 */
#define FFI_SIZE 452
void nt_gdi_get_font_family_info(struct call *c)
{
    uint8_t lfw[92];
    int32_t want = 0;
    if (!arg(c, 1) || !arg(c, 2) || !arg(c, 3) || peek(c->q.pid, arg(c, 1), lfw, sizeof lfw) ||
        peek(c->q.pid, arg(c, 3), &want, 4) || want <= 0) {
        done_value(c, (uint64_t)-1);
        return;
    }
    uint16_t *face = (uint16_t *)(lfw + 28);
    char asked[33];
    int an = 0;
    for (; an < 32 && face[an]; an++)
        asked[an] = face[an] < 128 ? (char)face[an] : '?';
    asked[an] = 0;
    uint8_t cs = lfw[23];
    int32_t got = 0, avail = 0;
    char name[64];
    int fixed, r;
    for (int i = 0; (r = font_family(i, name, sizeof name, &fixed)) >= 0; i++) {
        if (!r || (an && strcasecmp(name, asked)))
            continue;
        struct logfont lf = { .height = -16, .weight = 400 };
        for (int k = 0; k < 31 && name[k]; k++)
            lf.face[k] = (uint8_t)name[k];
        struct font *f = font_realize(&lf);
        if (!f)
            continue;
        const struct textmetric *t = font_metrics(f);
        if (cs != 1 /* DEFAULT_CHARSET */ && cs != t->char_set)
            continue;
        avail++;
        if (got >= want)
            continue;
        uint8_t o[FFI_SIZE] = { 0 }, tm[W32K_TMW_INTERNAL_SIZE];
        *(int32_t *)(o + 0) = t->height;
        *(int32_t *)(o + 4) = t->ave_char_width;
        *(int32_t *)(o + 16) = 400;
        o[23] = t->char_set;
        o[24] = 3 /* OUT_STROKE_PRECIS */, o[25] = 2 /* CLIP_STROKE_PRECIS */, o[26] = 1 /* DRAFT_QUALITY */;
        o[27] = (uint8_t)((t->pitch_and_family & 0xF0) | (fixed ? 1 : 2));
        static const char regular[] = "Regular", western[] = "Western";
        for (int k = 0; k < 31 && name[k]; k++) {
            *(uint16_t *)(o + 28 + 2 * k) = (uint8_t)name[k];       /* lfFaceName */
            *(uint16_t *)(o + 92 + 2 * k) = (uint8_t)name[k];       /* elfFullName */
        }
        for (int k = 0; regular[k]; k++)
            *(uint16_t *)(o + 220 + 2 * k) = (uint8_t)regular[k];
        for (int k = 0; western[k] && t->char_set == 0; k++)
            *(uint16_t *)(o + 284 + 2 * k) = (uint8_t)western[k];
        tm_put(f, tm);
        memcpy(o + 348, tm, 60);                                    /* TEXTMETRICW */
        *(uint32_t *)(o + 408) = 0x40;                              /* ntmFlags: NTM_REGULAR */
        *(uint32_t *)(o + 412) = 2048;                              /* ntmSizeEM */
        *(uint32_t *)(o + 416) = (uint32_t)t->height;
        *(uint32_t *)(o + 420) = (uint32_t)t->ave_char_width;
        *(uint32_t *)(o + 440) = t->char_set == 2 ? 0x80000000u : 1; /* fsCsb[0]: symbol, else Latin 1 */
        *(uint32_t *)(o + 448) = 4;                                 /* TRUETYPE_FONTTYPE */
        if (poke(c->q.pid, arg(c, 2) + (uint64_t)got * FFI_SIZE, o, FFI_SIZE)) {
            done_value(c, (uint64_t)-1);
            return;
        }
        got++;
    }
    if (got > 0 && poke(c->q.pid, arg(c, 3), &avail, 4)) {
        done_value(c, (uint64_t)-1);
        return;
    }
    done_value(c, (uint64_t)(int64_t)got);
}

/* NtGdiSetLayout(hdc, wox, layout): the old one (GDI_ERROR: no DC). Kept in DC_ATTR (GetLayout reads it there);
   right-to-left mirroring is not drawn yet */
void nt_gdi_set_layout(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    if (!a) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    uint32_t old = *(uint32_t *)(a + W32K_DC_ATTR_dwLayout);
    *(uint32_t *)(a + W32K_DC_ATTR_dwLayout) = (uint32_t)arg(c, 2);
    if ((uint32_t)arg(c, 2) & 1) {      /* LAYOUT_RTL */
        static int said;
        if (!said++)
            fprintf(stderr, "not: SetLayout: right-to-left kept, not drawn mirrored\n");
    }
    done_value(c, old);
}

/* NtGdiGetTextMetricsW(hdc, TMW_INTERNAL *, size) */
void nt_gdi_get_text_metrics_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    uint32_t size = (uint32_t)arg(c, 2);
    uint8_t o[W32K_TMW_INTERNAL_SIZE];
    if (!f || !arg(c, 1)) {
        done_value(c, 0);
        return;
    }
    tm_put(f, o);
    if (size > sizeof o)
        size = sizeof o;
    done_value(c, poke(c->q.pid, arg(c, 1), o, size) ? 0 : 1);
}

/* NtGdiGetOutlineTextMetricsInternalW(hdc, size, OUTLINETEXTMETRICW *, TMDIFF *): the metrics and their four
   names (their offsets from the start in the otmp fields), the size they need; 0: no font. Ours: TrueType's
   em square from the font's head table, the rest from its text metrics */
void nt_gdi_get_outline_text_metrics_internal_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    if (!f) {
        done_value(c, 0);
        return;
    }
    const struct textmetric *t = font_metrics(f);
    uint16_t face[64];
    int n = font_face_name(f, face, 63);
    if (n < 0)
        n = 0;
    face[n] = 0;
    static const uint16_t regular[] = { 'R', 'e', 'g', 'u', 'l', 'a', 'r', 0 };
    enum { OTM = 232 };                         /* sizeof (OUTLINETEXTMETRICW), x64 */
    uint32_t fs = (uint32_t)(n + 1) * 2, need = OTM + 3 * fs + sizeof regular;
    uint8_t *o = calloc(1, need);
    uint8_t tm[W32K_TMW_INTERNAL_SIZE];
    tm_put(f, tm);
    memcpy(o + 4, tm, W32K_TEXTMETRICW_SIZE);
    uint8_t head[20];
    uint32_t em = 2048;
    if (font_data(f, 'h' | 'e' << 8 | 'a' << 16 | (uint32_t)'d' << 24, 0, head, 20) == 20)
        em = (uint32_t)head[18] << 8 | head[19];
    int32_t ul = 0, us = 1;
    font_underline(f, &ul, &us);
    int32_t asc = t->ascent, desc = t->descent, h = t->height;
    int32_t v[] = { (int32_t)need, 0 };
    memcpy(o, v, 4);
#define P(off, x) do { int32_t x_ = (x); memcpy(o + (off), &x_, 4); } while (0)
    P(76, t->italic ? 1 : (t->weight >= 700 ? 0x20 : 0x40));   /* fsSelection: italic, bold, regular */
    P(84, 1);                                   /* slope rise, run 0: upright */
    P(92, t->italic ? -120 : 0);
    P(96, (int32_t)em);
    P(100, asc);
    P(104, -desc);
    P(108, t->external_leading);
    P(112, asc * 7 / 10);                       /* cap height, x height: Latin faces' proportions */
    P(116, asc / 2);
    P(120, 0); P(124, asc); P(128, t->max_char_width); P(132, -desc);    /* font box */
    P(136, asc); P(140, -desc); P(144, t->external_leading); P(148, 9);
    P(152, h * 6 / 10); P(156, h * 6 / 10); P(160, 0); P(164, desc);        /* subscript */
    P(168, h * 6 / 10); P(172, h * 6 / 10); P(176, 0); P(180, asc / 2);     /* superscript */
    P(184, us); P(188, asc * 3 / 10); P(192, us); P(196, -ul);
#undef P
    uint64_t off = OTM;
    memcpy(o + OTM, face, fs);                  /* family, face, full: the face's name; style: Regular */
    memcpy(o + OTM + fs, face, fs);
    memcpy(o + OTM + 2 * fs, regular, sizeof regular);
    memcpy(o + OTM + 2 * fs + sizeof regular, face, fs);
    uint64_t p[4] = { off, off + fs, off + 2 * fs, off + 2 * fs + sizeof regular };
    memcpy(o + 200, p, sizeof p);
    if (arg(c, 3)) {
        uint8_t d[8];
        memcpy(d, tm + W32K_TMW_INTERNAL_Diff, 8);
        poke(c->q.pid, arg(c, 3), d, 8);
    }
    uint32_t size = (uint32_t)arg(c, 1);
    if (arg(c, 2) && size) {
        if (size > need)
            size = need;
        if (poke(c->q.pid, arg(c, 2), o, size))
            need = 0;
    }
    free(o);
    done_value(c, need);
}

/* NtGdiGetTransform(hdc, which, XFORM *): ours has no transforms: the identity */
void nt_gdi_get_transform(struct call *c)
{
    struct gobj *dc;
    float x[6] = { 1, 0, 0, 1, 0, 0 };
    done_value(c, dc_attr(c, arg(c, 0), &dc) && arg(c, 2) && !poke(c->q.pid, arg(c, 2), x, sizeof x));
}

/* the string argument of the extent calls (n characters at user address u); 0: not read */
static uint16_t *str_arg(struct call *c, uint64_t u, int32_t n)
{
    if (n < 0 || n > 0x10000 || (n && !u))
        return 0;
    uint16_t *s = malloc((size_t)(n ? n : 1) * 2);
    if (s && n && peek(c->q.pid, u, s, (size_t)n * 2)) {
        free(s);
        return 0;
    }
    return s;
}

/* NtGdiGetTextExtent(hdc, WCHAR *, count, SIZE *, flags) */
void nt_gdi_get_text_extent(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    int32_t n = (int32_t)arg(c, 2);
    uint16_t *s = f ? str_arg(c, arg(c, 1), n) : 0;
    if (!s) {
        done_value(c, 0);
        return;
    }
    int32_t sz[2] = { text_width_i(f, s, n, *(int32_t *)(a + W32K_DC_ATTR_lTextExtra), (arg(c, 4) & 1) != 0 /* GTEF_INDICES */),
                      font_metrics(f)->height };
    free(s);
    done_value(c, poke(c->q.pid, arg(c, 3), sz, 8) ? 0 : 1);
}

/* NtGdiGetTextExtentExW(hdc, WCHAR *, count, max extent, ULONG *fit, ULONG *dx, SIZE *, flags) */
void nt_gdi_get_text_extent_ex_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    int32_t n = (int32_t)arg(c, 2);
    uint16_t *s = f ? str_arg(c, arg(c, 1), n) : 0;
    uint32_t *dx = s ? malloc((size_t)(n ? n : 1) * 4) : 0;
    if (!dx) {
        free(s);
        done_value(c, 0);
        return;
    }
    int32_t extra = *(int32_t *)(a + W32K_DC_ATTR_lTextExtra), w = 0;
    uint32_t max = (uint32_t)arg(c, 3), fit = 0;
    for (int i = 0; i < n;) {
        int at = i;
        w += font_advance(f, next_ch(s, n, &i, (arg(c, 7) & 1) != 0 /* GTEF_INDICES */)) + extra;
        for (int k = at; k < i; k++)
            dx[k] = (uint32_t)w;
        if ((uint32_t)w <= max)
            fit = (uint32_t)i;
    }
    int32_t sz[2] = { w, font_metrics(f)->height };
    int bad = (arg(c, 4) && poke(c->q.pid, arg(c, 4), &fit, 4)) ||
              (arg(c, 5) && n && poke(c->q.pid, arg(c, 5), dx, (size_t)n * 4)) ||
              (arg(c, 6) && poke(c->q.pid, arg(c, 6), sz, 8));
    free(s);
    free(dx);
    done_value(c, bad ? 0 : 1);
}

/* NtGdiGetCharWidthW(hdc, first, count, WCHAR *list, flags, buffer): INTs (GCW_NOFLOAT) or FLOATs */
void nt_gdi_get_char_width_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    int32_t n = (int32_t)arg(c, 2);
    uint16_t *list = f && arg(c, 3) ? str_arg(c, arg(c, 3), n) : 0;
    int32_t *out = f && n >= 0 && n <= 0x10000 ? malloc((size_t)(n ? n : 1) * 4) : 0;
    if (!out || (arg(c, 3) && !list) || !arg(c, 5)) {
        free(list);
        free(out);
        done_value(c, 0);
        return;
    }
    for (int32_t i = 0; i < n; i++) {
        uint32_t ch = list ? list[i] : (uint32_t)arg(c, 1) + (uint32_t)i;
        int adv = font_advance(f, (arg(c, 4) & 8 /* GCW_INDICES */) ? FONT_GLYPH_INDEX | (ch & 0xFFFF) : ch);
        if (arg(c, 4) & 2)              /* GCW_NOFLOAT */
            out[i] = adv;
        else {
            float v = (float)adv;
            memcpy(&out[i], &v, 4);
        }
    }
    int bad = n && poke(c->q.pid, arg(c, 5), out, (size_t)n * 4);
    free(list);
    free(out);
    done_value(c, bad ? 0 : 1);
}

/* NtGdiGetCharABCWidthsW(hdc, first, count, WCHAR *list, flags, buffer): ABCs (GCABCW_NOFLOAT) or ABCFLOATs */
void nt_gdi_get_char_abc_widths_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    int32_t n = (int32_t)arg(c, 2);
    uint16_t *list = f && arg(c, 3) ? str_arg(c, arg(c, 3), n) : 0;
    int32_t *out = f && n >= 0 && n <= 0x10000 ? malloc((size_t)(n ? n : 1) * 12) : 0;
    if (!out || (arg(c, 3) && !list) || !arg(c, 5)) {
        free(list);
        free(out);
        done_value(c, 0);
        return;
    }
    for (int32_t i = 0; i < n; i++) {
        uint32_t ch = list ? list[i] : (uint32_t)arg(c, 1) + (uint32_t)i;
        if (arg(c, 4) & 2)              /* GCABCW_INDICES */
            ch = FONT_GLYPH_INDEX | (ch & 0xFFFF);
        int w = 0, h, gx = 0, gy, adv = font_advance(f, ch);
        if (!font_glyph(f, ch, &w, &h, &gx, &gy))
            w = 0, gx = 0;
        int32_t abc[3] = { gx, w, adv - gx - w };
        if (arg(c, 4) & 1)              /* GCABCW_NOFLOAT */
            memcpy(&out[3 * i], abc, 12);
        else
            for (int k = 0; k < 3; k++) {
                float v = (float)abc[k];
                memcpy(&out[3 * i + k], &v, 4);
            }
    }
    int bad = n && poke(c->q.pid, arg(c, 5), out, (size_t)n * 12);
    free(list);
    free(out);
    done_value(c, bad ? 0 : 1);
}

/* NtGdiGetTextFaceW(hdc, count, WCHAR *, alias): the characters it took, with the 0 (none given: the length needed) */
void nt_gdi_get_text_face_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    const struct logfont *lf = a ? lf_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    uint16_t name[32] = { 0 };
    int len = 0;
    if (lf && lf->face[0])
        while (len < 31 && lf->face[len])
            name[len] = lf->face[len], len++;
    else if (f)
        len = font_face_name(f, name, 31);
    if (!lf) {
        done_value(c, 0);
        return;
    }
    int32_t max = (int32_t)arg(c, 1);
    if (!arg(c, 2)) {
        done_value(c, (uint64_t)(len + 1));
        return;
    }
    if (max <= 0) {
        done_value(c, 0);
        return;
    }
    int k = len + 1 < max ? len + 1 : max;
    name[k - 1] = 0;
    done_value(c, poke(c->q.pid, arg(c, 2), name, (size_t)k * 2) ? 0 : (uint64_t)k);
}

/* ---- regions (rectangles so far) and clipping ---- */

static void clip_set(struct gobj *dc, const int32_t *r)
{
    dc->clipped = r != 0;
    if (r)
        memcpy(dc->cliprect, r, 16);
    rs_free(dc->rs);
    dc->rs = 0;
}

/* the DC's clip now the set rs (taken); its complexity */
static int clip_set_rs(struct gobj *dc, struct rset *rs)
{
    int k = rs_kind(rs);
    int32_t b[4];
    rs_box(rs, b);
    clip_set(dc, b);
    if (k == 3)
        dc->rs = rs;
    else
        rs_free(rs);
    return k;
}

/* all a DC can draw on (device coordinates): a memory DC's bitmap, else its visible rectangle */
static struct gobj *dc_bitmap(struct gobj *dc);
static void dc_full(struct gobj *dc, int32_t r[4])
{
    struct gobj *bm = dc->memory ? dc_bitmap(dc) : 0;
    uint8_t *a = attr_ptr(dc->pid, dc->attr);
    memset(r, 0, 16);
    if (bm)
        r[2] = bm->bm->width, r[3] = bm->bm->height;
    else if (a)
        memcpy(r, a + W32K_DC_ATTR_VisRectRegion + W32K_RGN_ATTR_Rect, 16);
}

/* the DC's clip as a set (none: all it can draw on) */
static struct rset *clip_get(struct gobj *dc)
{
    int32_t r[4];
    if (dc->clipped && dc->rs)
        return rs_copy(dc->rs);
    if (dc->clipped)
        return rs_rect(dc->cliprect);
    dc_full(dc, r);
    return rs_rect(r);
}

/* the DC's logical to device offset (its viewport less its window origin) */
static void dc_org(struct gobj *dc, int32_t *dx, int32_t *dy)
{
    uint8_t *a = attr_ptr(dc->pid, dc->attr);
    *dx = *dy = 0;
    if (a) {
        int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
        *dx = vo[0] - wo[0], *dy = vo[1] - wo[1];
    }
}

/* a region's rectangle (gdi32 keeps it in the region's RGN_ATTR); its complexity: 1 null, 2 simple, 3 complex */
static int region_rect(uint64_t h, int32_t r[4])
{
    struct gobj *o = gobj_get(h, LO_REGION);
    uint8_t *a = o ? attr_ptr(o->pid, o->attr) : 0;
    if (!a)
        return 0;
    memcpy(r, a + W32K_RGN_ATTR_Rect, 16);
    return *(int32_t *)(a + W32K_RGN_ATTR_iComplexity);
}

/* a region's rectangles: complex ones NOT's, the rest RGN_ATTR's (gdi32 changes simple ones itself) */
static struct rset *region_get(uint64_t h)
{
    struct gobj *o = gobj_get(h, LO_REGION);
    uint8_t *a = o ? attr_ptr(o->pid, o->attr) : 0;
    if (!a)
        return 0;
    int k = *(int32_t *)(a + W32K_RGN_ATTR_iComplexity);
    if (k == 3 && o->rs)
        return rs_copy(o->rs);
    return k >= 2 ? rs_rect((const int32_t *)(a + W32K_RGN_ATTR_Rect)) : rs_new();
}

/* region h now the set rs (taken); its complexity (0: no region) */
static int region_put(uint64_t h, struct rset *rs)
{
    struct gobj *o = gobj_get(h, LO_REGION);
    uint8_t *a = o ? attr_ptr(o->pid, o->attr) : 0;
    if (!a || !rs) {
        rs_free(rs);
        return 0;
    }
    int k = rs_kind(rs);
    int32_t b[4];
    rs_box(rs, b);
    rs_free(o->rs);
    o->rs = k == 3 ? rs : 0;
    if (k != 3)
        rs_free(rs);
    memcpy(a + W32K_RGN_ATTR_Rect, b, 16);
    *(uint32_t *)(a + W32K_RGN_ATTR_iComplexity) = (uint32_t)k;
    *(uint32_t *)(a + W32K_RGN_ATTR_AttrFlags) = 0x10;      /* ATTR_RGN_VALID */
    return k;
}

static uint64_t region_make(int pid)
{
    struct gobj *o;
    uint32_t a = attr_alloc(pid, W32K_RGN_ATTR_SIZE);
    uint64_t h = a ? gobj_new(LO_REGION, pid, 0, &o) : 0;
    if (!h) {
        attr_free(pid, a);
        return 0;
    }
    gobj_attr(h, o, a);
    return h;
}

/* a new region of the set rs (taken) */
static void region_new_done(struct call *c, struct rset *rs)
{
    uint64_t h = rs ? region_make(c->q.pid) : 0;
    if (h)
        region_put(h, rs);
    else
        rs_free(rs);
    done_value(c, h);
}

/* NtGdiCreateEllipticRgn(l, t, r, b), NtGdiCreateRoundRectRgn(l, t, r, b, w, h) */
void nt_gdi_create_elliptic_rgn(struct call *c)
{
    region_new_done(c, rs_ellipse((int32_t)arg(c, 0), (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3)));
}

void nt_gdi_create_round_rect_rgn(struct call *c)
{
    region_new_done(c, rs_round_rect((int32_t)arg(c, 0), (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3),
                                     (int32_t)arg(c, 4), (int32_t)arg(c, 5)));
}

/* NtGdiExtCreateRegion(XFORM *, bytes, RGNDATA *): (a transform: not applied) */
void nt_gdi_ext_create_region(struct call *c)
{
    uint32_t hd[8], size = (uint32_t)arg(c, 1);
    if (size < 32 || peek(c->q.pid, arg(c, 2), hd, 32) || hd[0] < 32 || hd[1] != 1 /* RDH_RECTANGLES */ ||
        hd[2] > (size - hd[0]) / 16 || hd[2] > 65536) {
        done_value(c, 0);
        return;
    }
    int32_t (*r)[4] = malloc((size_t)hd[2] * 16 + 16);
    struct rset *rs = r && !peek(c->q.pid, arg(c, 2) + hd[0], r, (size_t)hd[2] * 16) ? rs_new() : 0;
    for (uint32_t i = 0; rs && i < hd[2]; i++) {
        int32_t *q = r[i];
        rs_add(rs, q[0] < q[2] ? q[0] : q[2], q[1] < q[3] ? q[1] : q[3], q[0] < q[2] ? q[2] : q[0], q[1] < q[3] ? q[3] : q[1]);
    }
    free(r);
    struct rset *n = rs ? rs_norm(rs) : 0;
    rs_free(rs);
    region_new_done(c, n);
}

/* NtGdiGetRegionData(h, bytes, RGNDATA *): the bytes it needs (no buffer); bytes when it fit; 0 too small */
void nt_gdi_get_region_data(struct call *c)
{
    struct rset *rs = region_get(arg(c, 0));
    if (!rs) {
        done_value(c, 0);
        return;
    }
    uint32_t need = 32 + 16 * (uint32_t)rs->n, size = (uint32_t)arg(c, 1);
    uint64_t v = need;
    if (arg(c, 2)) {
        uint8_t *b = size >= need ? calloc(1, need) : 0;
        v = 0;
        if (b) {
            uint32_t hd[4] = { 32, 1, (uint32_t)rs->n, 16 * (uint32_t)rs->n };
            memcpy(b, hd, 16);
            rs_box(rs, (int32_t *)(b + 16));
            if (rs->n)
                memcpy(b + 32, rs->r, 16 * (size_t)rs->n);
            v = poke(c->q.pid, arg(c, 2), b, need) ? 0 : size;
            free(b);
        }
    }
    rs_free(rs);
    done_value(c, v);
}

/* NtGdiCombineRgn(dest, src1, src2, mode): RGN_AND 1, OR 2, XOR 3, DIFF 4, COPY 5; the result's complexity */
void nt_gdi_combine_rgn(struct call *c)
{
    uint32_t mode = (uint32_t)arg(c, 3);
    struct rset *a = region_get(arg(c, 1)), *b = mode != 5 ? region_get(arg(c, 2)) : 0;
    int ok = a && (mode == 5 || b) && mode >= 1 && mode <= 5 && gobj_get(arg(c, 0), LO_REGION);
    struct rset *r = ok ? rs_combine(a, b, (int)mode) : 0;
    rs_free(a);
    rs_free(b);
    done_value(c, (uint64_t)region_put(arg(c, 0), r));
}

/* NtGdiGetRgnBox(h, RECT *): its complexity */
void nt_gdi_get_rgn_box(struct call *c)
{
    struct rset *rs = region_get(arg(c, 0));
    int32_t b[4];
    rs_box(rs, b);
    int k = rs && !poke(c->q.pid, arg(c, 1), b, 16) ? rs_kind(rs) : 0;
    rs_free(rs);
    done_value(c, (uint64_t)k);
}

/* NtGdiOffsetRgn(h, dx, dy): its complexity */
void nt_gdi_offset_rgn(struct call *c)
{
    struct rset *rs = region_get(arg(c, 0));
    rs_offset(rs, (int32_t)arg(c, 1), (int32_t)arg(c, 2));
    done_value(c, (uint64_t)region_put(arg(c, 0), rs));
}

/* NtGdiPtInRegion(h, x, y), NtGdiRectInRegion(h, RECT *) */
void nt_gdi_pt_in_region(struct call *c)
{
    struct rset *rs = region_get(arg(c, 0));
    int in = rs_has(rs, (int32_t)arg(c, 1), (int32_t)arg(c, 2));
    rs_free(rs);
    done_value(c, (uint64_t)in);
}

void nt_gdi_rect_in_region(struct call *c)
{
    struct rset *rs = region_get(arg(c, 0));
    int32_t r[4], t;
    int in = 0;
    if (rs && !peek(c->q.pid, arg(c, 1), r, 16)) {
        if (r[0] > r[2])
            t = r[0], r[0] = r[2], r[2] = t;
        if (r[1] > r[3])
            t = r[1], r[1] = r[3], r[3] = t;
        in = rs_touches(rs, r);
    }
    rs_free(rs);
    done_value(c, (uint64_t)in);
}

/* NtGdiSetRectRgn(h, l, t, r, b) */
void nt_gdi_set_rect_rgn(struct call *c)
{
    int32_t r[4] = { (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3), (int32_t)arg(c, 4) }, t;
    if (r[0] > r[2])
        t = r[0], r[0] = r[2], r[2] = t;
    if (r[1] > r[3])
        t = r[1], r[1] = r[3], r[3] = t;
    done_value(c, region_put(arg(c, 0), rs_rect(r)) != 0);
}

/* NtGdiEqualRgn(a, b) */
void nt_gdi_equal_rgn(struct call *c)
{
    struct rset *a = region_get(arg(c, 0)), *b = region_get(arg(c, 1));
    int eq = a && b && rs_equal(a, b);
    rs_free(a);
    rs_free(b);
    done_value(c, (uint64_t)eq);
}

static int pat_blt(struct gobj *dc, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rop, uint64_t hbr,
                   uint32_t dc_brush, int32_t vx, int32_t vy);

/* a set's rectangles patterned (logical coordinates) */
static int rs_pat(struct gobj *dc, const struct rset *rs, uint32_t rop, uint64_t hbr)
{
    int32_t dx, dy;
    dc_org(dc, &dx, &dy);
    for (int i = 0; rs && i < rs->n; i++)
        pat_blt(dc, rs->r[i][0], rs->r[i][1], rs->r[i][2] - rs->r[i][0], rs->r[i][3] - rs->r[i][1], rop, hbr, 0, dx, dy);
    return rs != 0;
}

/* NtGdiFillRgn(hdc, hrgn, hbr), NtGdiInvertRgn(hdc, hrgn), NtGdiFrameRgn(hdc, hrgn, hbr, w, h) */
void nt_gdi_fill_rgn(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct rset *rs = dc ? region_get(arg(c, 1)) : 0;
    done_value(c, (uint64_t)rs_pat(dc, rs, 0xF00021 /* PATCOPY */, arg(c, 2)));
    rs_free(rs);
}

void nt_gdi_invert_rgn(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct rset *rs = dc ? region_get(arg(c, 1)) : 0;
    done_value(c, (uint64_t)rs_pat(dc, rs, 0x550009 /* DSTINVERT */, 0));
    rs_free(rs);
}

void nt_gdi_frame_rgn(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct rset *rs = dc ? region_get(arg(c, 1)) : 0, *in = rs_copy(rs), *frame = 0;
    int32_t w = (int32_t)arg(c, 3), h = (int32_t)arg(c, 4);
    int32_t off[4][2] = { { w, 0 }, { -w, 0 }, { 0, h }, { 0, -h } };
    for (int i = 0; in && i < 4; i++) {         /* (the inside: what stays in when moved w or h any way) */
        struct rset *m = rs_copy(rs), *n = 0;
        if (m) {
            rs_offset(m, off[i][0], off[i][1]);
            n = rs_combine(in, m, RS_AND);
        }
        rs_free(m);
        rs_free(in);
        in = n;
    }
    frame = in ? rs_combine(rs, in, RS_DIFF) : 0;
    done_value(c, (uint64_t)rs_pat(dc, frame, 0xF00021, arg(c, 2)));
    rs_free(rs);
    rs_free(in);
    rs_free(frame);
}

/* NtGdiCreateRectRgn(l, t, r, b) */
void nt_gdi_create_rect_rgn(struct call *c)
{
    uint64_t h = region_make(c->q.pid);
    if (!h) {
        done_value(c, 0);
        return;
    }
    uint32_t a = gobj_get(h, LO_REGION)->attr;
    int32_t r[4] = { (int32_t)arg(c, 0), (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3) }, t;
    if (r[0] > r[2])
        t = r[0], r[0] = r[2], r[2] = t;
    if (r[1] > r[3])
        t = r[1], r[1] = r[3], r[3] = t;
    uint8_t *p = attr_ptr(c->q.pid, a);
    *(uint32_t *)(p + W32K_RGN_ATTR_AttrFlags) = 0x10;      /* ATTR_RGN_VALID */
    *(uint32_t *)(p + W32K_RGN_ATTR_iComplexity) = r[0] < r[2] && r[1] < r[3] ? 2 : 1;
    memcpy(p + W32K_RGN_ATTR_Rect, r, 16);
    done_value(c, h);
}

/* NtGdiExtSelectClipRgn(hdc, hrgn, mode): the clip combined with the region (device coordinates): RGN_AND,
   OR, XOR, DIFF, COPY (no region: none, unclipped); the result's complexity */
void nt_gdi_ext_select_clip_rgn(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint32_t mode = (uint32_t)arg(c, 2);
    if (!dc || mode < 1 || mode > 5 || (!arg(c, 1) && mode != 5)) {
        done_value(c, 0);
        return;
    }
    if (!arg(c, 1)) {
        clip_set(dc, 0);
        done_value(c, 2);
        return;
    }
    struct rset *r = region_get(arg(c, 1)), *cur = mode != 5 ? clip_get(dc) : 0;
    struct rset *n = r && (mode == 5 || cur) ? rs_combine(mode == 5 ? r : cur, mode == 5 ? 0 : r, (int)mode) : 0;
    rs_free(r);
    rs_free(cur);
    done_value(c, n ? (uint64_t)clip_set_rs(dc, n) : 0);
}

/* the clip combined with a rectangle in logical coordinates (IntersectClipRect: AND, ExcludeClipRect: DIFF) */
static void clip_rect_op(struct call *c, int mode)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    if (!dc) {
        done_value(c, 0);
        return;
    }
    int32_t dx, dy, t;
    dc_org(dc, &dx, &dy);
    int32_t r[4] = { (int32_t)arg(c, 1) + dx, (int32_t)arg(c, 2) + dy, (int32_t)arg(c, 3) + dx, (int32_t)arg(c, 4) + dy };
    if (r[0] > r[2])
        t = r[0], r[0] = r[2], r[2] = t;
    if (r[1] > r[3])
        t = r[1], r[1] = r[3], r[3] = t;
    struct rset *cur = clip_get(dc), *q = rs_rect(r), *n = cur && q ? rs_combine(cur, q, mode) : 0;
    rs_free(cur);
    rs_free(q);
    done_value(c, n ? (uint64_t)clip_set_rs(dc, n) : 0);
}

/* NtGdiIntersectClipRect(hdc, l, t, r, b), NtGdiExcludeClipRect(hdc, l, t, r, b) */
void nt_gdi_intersect_clip_rect(struct call *c)
{
    clip_rect_op(c, RS_AND);
}

void nt_gdi_exclude_clip_rect(struct call *c)
{
    clip_rect_op(c, RS_DIFF);
}

/* NtGdiOffsetClipRgn(hdc, dx, dy): (logical units; none: nothing moves) */
void nt_gdi_offset_clip_rgn(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    if (!dc) {
        done_value(c, 0);
        return;
    }
    if (!dc->clipped) {
        done_value(c, 2);
        return;
    }
    struct rset *cur = clip_get(dc);
    rs_offset(cur, (int32_t)arg(c, 1), (int32_t)arg(c, 2));
    done_value(c, cur ? (uint64_t)clip_set_rs(dc, cur) : 0);
}

/* NtGdiGetRandomRgn(hdc, hrgn, which): CLIPRGN (1), APIRGN (3): the DC's clip into hrgn (1; 0: none);
   SYSRGN (4): its visible rectangle, in screen coordinates */
/* NtGdiGetNearestColor(hdc, COLORREF): NOT's DCs are true colour: the colour itself (a palette index's, PALETTEINDEX:
   CLR_INVALID, no palettes here) */
void nt_gdi_get_nearest_color(struct call *c)
{
    uint32_t cr = (uint32_t)arg(c, 1);
    if (!gobj_get(arg(c, 0), LO_DC) || (cr >> 24) == 1) {
        done_value(c, 0xFFFFFFFF);
        return;
    }
    done_value(c, cr & 0xFFFFFF);
}

void nt_gdi_get_random_rgn(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC), *rg = gobj_get(arg(c, 1), LO_REGION);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0, *ra = rg ? attr_ptr(rg->pid, rg->attr) : 0;
    uint32_t which = (uint32_t)arg(c, 2);
    int32_t r[4];
    if (!a || !ra) {
        done_value(c, (uint64_t)-1);
        return;
    }
    if (which == 1 || which == 3) {
        if (!dc->clipped) {
            done_value(c, 0);
            return;
        }
        region_put(arg(c, 1), clip_get(dc));
        done_value(c, 1);
        return;
    } else if (which == 4) {
        memcpy(r, a + W32K_DC_ATTR_VisRectRegion + W32K_RGN_ATTR_Rect, 16);
        if (dc->w) {
            int32_t *wr = rc(dc->w, dc->client);
            r[0] += wr[0], r[1] += wr[1], r[2] += wr[0], r[3] += wr[1];
        }
    } else {
        fprintf(stderr, "not: GetRandomRgn %u: not implemented\n", which);
        done_value(c, (uint64_t)-1);
        return;
    }
    memcpy(ra + W32K_RGN_ATTR_Rect, r, 16);
    *(uint32_t *)(ra + W32K_RGN_ATTR_iComplexity) = r[0] < r[2] && r[1] < r[3] ? 2 : 1;
    *(uint32_t *)(ra + W32K_RGN_ATTR_AttrFlags) |= 0x10;
    done_value(c, 1);
}

/* ---- the TEB's batch: run at the thread's next win32k call ---- */

#define BATCH_BUF 1240

void gdi_batch_flush(struct call *c)
{
    uint32_t count = 0, n;
    uint64_t teb = c->q.teb;
    struct { uint32_t offset, pad; uint64_t hdc; uint8_t buf[2 * BATCH_BUF]; } b;
    if (!teb || !w32k_area)
        return;
    if (w32k_wow(c->q.pid)) {           /* (a 32-bit gdi32's, in its TEB32: its commands as x64's, 0203) */
        int r = w32k32_batch(c->q.pid, teb, &b.hdc, b.buf, sizeof b.buf);
        if (r <= 0)
            return;
        n = (uint32_t)r;
    } else {
        if (peek(c->q.pid, teb + W32K_TEB_GdiBatchCount, &count, 4) || !count)
            return;
        if (peek(c->q.pid, teb + W32K_TEB_GdiTebBatch, &b, 16))
            return;
        n = b.offset < BATCH_BUF ? b.offset : BATCH_BUF;
        if (n && peek(c->q.pid, teb + W32K_TEB_GdiTebBatch + 16, b.buf, n))
            n = 0;
    }
    struct gobj *dc = gobj_get(b.hdc, LO_DC);
    if (verbose && !dc)
        fprintf(stderr, "not:   gdi batch: DC %#llx none\n", (unsigned long long)b.hdc);
    for (uint32_t at = 0; at + 4 <= n;) {
        uint16_t size = *(uint16_t *)(b.buf + at), cmd = *(uint16_t *)(b.buf + at + 2);
        if (size < 4 || at + size > n)
            break;
        const uint8_t *p = b.buf + at;
        switch (cmd) {
        case 0:                         /* GdiBCPatBlt */
            if (dc && size >= W32K_GDIBSPATBLT_SIZE) {
                /* (the DC's viewport, as win32k takes it: gdi32 leaves the command's ptlViewportOrg unset) */
                uint8_t *da = attr_ptr(dc->pid, dc->attr);
                int32_t vo[2] = { 0, 0 };
                uint32_t keep[2] = { 0, 0 };
                if (da) {
                    const int32_t *v = (const int32_t *)(da + W32K_DC_ATTR_ptlViewportOrg), *wo = (const int32_t *)(da + W32K_DC_ATTR_ptlWindowOrg);
                    vo[0] = v[0] - wo[0], vo[1] = v[1] - wo[1];
                    /* (the text and background colours of its moment, a pattern's two: they may be set back since) */
                    keep[0] = *(uint32_t *)(da + W32K_DC_ATTR_crForegroundClr);
                    keep[1] = *(uint32_t *)(da + W32K_DC_ATTR_crBackgroundClr);
                    *(uint32_t *)(da + W32K_DC_ATTR_crForegroundClr) = *(const uint32_t *)(p + W32K_GDIBSPATBLT_crForegroundClr);
                    *(uint32_t *)(da + W32K_DC_ATTR_crBackgroundClr) = *(const uint32_t *)(p + W32K_GDIBSPATBLT_crBackgroundClr);
                }
                pat_blt(dc, *(const int32_t *)(p + W32K_GDIBSPATBLT_nXLeft), *(const int32_t *)(p + W32K_GDIBSPATBLT_nYLeft),
                        *(const int32_t *)(p + W32K_GDIBSPATBLT_nWidth), *(const int32_t *)(p + W32K_GDIBSPATBLT_nHeight),
                        *(const uint32_t *)(p + W32K_GDIBSPATBLT_dwRop), *(const uint64_t *)(p + W32K_GDIBSPATBLT_hbrush),
                        *(const uint32_t *)(p + W32K_GDIBSPATBLT_crBrushClr), vo[0], vo[1]);
                if (da) {
                    *(uint32_t *)(da + W32K_DC_ATTR_crForegroundClr) = keep[0];
                    *(uint32_t *)(da + W32K_DC_ATTR_crBackgroundClr) = keep[1];
                }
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
        case 5:                         /* GdiBCExtSelClipRgn: RGN_COPY, a rectangle or none */
            if (dc && size >= W32K_GDIBSEXTSELCLPRGN_SIZE)
                clip_set(dc, (*(const uint32_t *)(p + W32K_GDIBSEXTSELCLPRGN_fnMode) & 0x80000000u) ? 0 :
                         (const int32_t *)(p + W32K_GDIBSEXTSELCLPRGN_rcl));
            break;
        case 4:                         /* GdiBCSetBrushOrg: patterns repeat from there */
            if (dc && size >= W32K_GDIBSSETBRHORG_ptlBrushOrigin + 8)    /* (gdi32 set DC_ATTR's already) */
                memcpy(dc->brush_org, p + W32K_GDIBSSETBRHORG_ptlBrushOrigin, 8);
            break;
        case 6:                         /* GdiBCSelObj: (a font: gdi32 keeps it in DC_ATTR's hlfntNew) */
            break;
        case 2:                         /* GdiBCTextOut */
            if (dc && size >= W32K_GDIBSTEXTOUT_SIZE)
                batch_text_out(dc, p, size);
            break;
        case 3:                         /* GdiBCExtTextOut: a rectangle filled, no text */
            if (dc && size >= W32K_GDIBSEXTTEXTOUT_SIZE) {
                const int32_t *vo = (const int32_t *)(p + W32K_GDIBSEXTTEXTOUT_ptlViewportOrg);
                struct text tx = { 0 };
                tx.options = *(const uint32_t *)(p + W32K_GDIBSEXTTEXTOUT_Options) & ~4u;
                memcpy(tx.rect, p + W32K_GDIBSEXTTEXTOUT_Rect, 16);
                tx.has_rect = 1;
                tx.bg = *(const uint32_t *)(p + W32K_GDIBSEXTTEXTOUT_ulBackgroundClr);
                tx.vx = vo[0], tx.vy = vo[1];
                text_out(dc, &tx);
            }
            break;
        default:
            fprintf(stderr, "not: gdi batch: command %u not implemented\n", cmd);
            break;
        }
        at += size;                     /* (exactly: gdi32 packs them so, a text's odd length too) */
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

/* ---- a window's frame (nt_win.c draws it: WM_NCPAINT, WM_NCACTIVATE), in window coordinates ---- */

static int frame_target(uint32_t w, const int32_t *clip, struct target *t)
{
    struct gobj dc = { .type = LO_DC, .w = w, .client = 0 };
    if (target_of(&dc, t))
        return -1;
    if (clip) {
        int32_t c[4] = { t->ox + clip[0], t->oy + clip[1], t->ox + clip[2], t->oy + clip[3] };
        for (int i = 0; i < 2; i++)
            if (c[i] > t->clip[i])
                t->clip[i] = c[i];
        for (int i = 2; i < 4; i++)
            if (c[i] < t->clip[i])
                t->clip[i] = c[i];
        if (t->clip[0] >= t->clip[2] || t->clip[1] >= t->clip[3])
            return -1;
    }
    return 0;
}

int gdi_has_family(const char *name)
{
    return font_has_family(name);
}

void gdi_frame_fill(uint32_t w, const int32_t r[4], uint32_t colorref)
{
    struct target t;
    if (r[0] < r[2] && r[1] < r[3] && !frame_target(w, 0, &t)) {
        if (verbose > 1)
            fprintf(stderr, "not:   frame fill w %#x %d,%d-%d,%d %#x\n", w, r[0], r[1], r[2], r[3], colorref);
        fill(&t, r[0], r[1], r[2] - r[0], r[3] - r[1], to_px(colorref));
    }
}

/* a bitmap's size; 0: no such bitmap */
int gdi_bitmap_size(uint64_t hbm, int32_t *cx, int32_t *cy)
{
    struct gobj *o = gobj_get(hbm, LO_BITMAP);
    if (!o || !o->bm)
        return 0;
    *cx = o->bm->width, *cy = o->bm->height;
    return 1;
}

/* a bitmap drawn at x, y in window w (window coordinates), within clip (0: the window): its alpha
   (premultiplied) blended where it has one; a monochrome one's black in fg (COLORREF), its white left (menus' check
   bitmaps, HBMMENU_* glyphs) */
void gdi_frame_bitmap(uint32_t w, const int32_t clip[4], int32_t x, int32_t y, uint64_t hbm, uint32_t fg)
{
    struct gobj *o = gobj_get(hbm, LO_BITMAP);
    struct target t;
    if (!o || !o->bm || !o->bm->px || frame_target(w, clip, &t))
        return;
    struct surf *b = o->bm;
    int32_t x0 = t.ox + x, y0 = t.oy + y, x1 = x0 + b->width, y1 = y0 + b->height;
    if (x0 < t.clip[0]) x0 = t.clip[0];
    if (y0 < t.clip[1]) y0 = t.clip[1];
    if (x1 > t.clip[2]) x1 = t.clip[2];
    if (y1 > t.clip[3]) y1 = t.clip[3];
    if (x0 >= x1 || y0 >= y1)
        return;
    uint32_t f = to_px(fg);
    for (int32_t yy = y0; yy < y1; yy++)
        for (int32_t xx = x0; xx < x1; xx++) {
            size_t si = (size_t)(yy - t.oy - y) * (size_t)b->width + (size_t)(xx - t.ox - x);
            uint32_t sp = b->px[si] & 0xFFFFFF, *dp = &t.s->px[(size_t)yy * (size_t)t.s->width + (size_t)xx];
            if (o->bpp == 1) {
                if (!sp)
                    *dp = f;
            } else if (b->a) {
                uint32_t a = b->a[si], d = *dp, r = 0;
                for (int sh = 0; sh < 24; sh += 8) {    /* (premultiplied, as AlphaBlend's AC_SRC_ALPHA) */
                    uint32_t v = ((sp >> sh) & 0xFF) + ((d >> sh) & 0xFF) * (255 - a) / 255;
                    r |= (v > 255 ? 255 : v) << sh;
                }
                *dp = r;
            } else
                *dp = sp;
        }
    int32_t d[4] = { x0, y0, x1, y1 };
    display_damage(t.top, d);
}

/* every other pixel one colour, the rest the other (as the 0x55AA brush): window coordinates */
void gdi_frame_dither(uint32_t w, const int32_t r[4], uint32_t c0, uint32_t c1)
{
    if (verbose > 1)
        fprintf(stderr, "not:   gdi_frame_dither w %#x %d,%d-%d,%d %d %d\n", w, r[0], r[1], r[2], r[3], 0, 0);
    struct target t;
    if (r[0] >= r[2] || r[1] >= r[3] || frame_target(w, 0, &t))
        return;
    int32_t x0 = t.ox + r[0], y0 = t.oy + r[1], x1 = t.ox + r[2], y1 = t.oy + r[3];
    if (x0 < t.clip[0]) x0 = t.clip[0];
    if (y0 < t.clip[1]) y0 = t.clip[1];
    if (x1 > t.clip[2]) x1 = t.clip[2];
    if (y1 > t.clip[3]) y1 = t.clip[3];
    if (x0 >= x1 || y0 >= y1)
        return;
    uint32_t p[2] = { to_px(c0), to_px(c1) };
    for (int32_t y = y0; y < y1; y++)
        for (int32_t x = x0; x < x1; x++)
            t.s->px[(size_t)y * t.s->width + (size_t)x] = p[(x + y) & 1];
    int32_t d[4] = { x0, y0, x1, y1 };
    display_damage(t.top, d);
}

int32_t gdi_frame_text_width(const struct logfont *lf, const uint16_t *s, int n, int32_t *height)
{
    struct font *f = font_realize(lf);
    if (!f)
        return 0;
    if (height)
        *height = font_metrics(f)->height;
    return text_width(f, s, n, 0);
}

/* text with its cell's top left at (x, y), clipped to clip; its width */
int32_t gdi_frame_text(uint32_t w, const int32_t clip[4], int32_t x, int32_t y, const uint16_t *s, int n,
                       const struct logfont *lf, uint32_t colorref)
{
    struct target t;
    struct font *f = font_realize(lf);
    if (!f || frame_target(w, clip, &t))
        return 0;
    int32_t base = y + font_metrics(f)->ascent, pen = x;
    uint32_t px = to_px(colorref);
    for (int i = 0; i < n;) {
        uint32_t ch = next_char(s, n, &i);
        int gw, gh, gx, gy;
        const uint8_t *bits = font_glyph(f, ch, &gw, &gh, &gx, &gy);
        if (bits)
            blend(&t, t.ox + pen + gx, t.oy + base + gy, bits, gw, gh, px, 0);
        pen += font_advance(f, ch);
    }
    int32_t d[4] = { t.clip[0], t.clip[1], t.clip[2], t.clip[3] };
    display_damage(t.top, d);
    return pen - x;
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
    *(uint64_t *)(d + W32K_DC_ATTR_hlfntNew) = stock[13];       /* SYSTEM_FONT */
    *(uint32_t *)(d + W32K_DC_ATTR_lBkMode) = 2;                /* OPAQUE */
    d[W32K_DC_ATTR_jBkMode] = 2;
    int32_t *wr = rc(w, client);        /* (its visible rectangle, which gdi32 checks clip regions against) */
    uint32_t vis[6] = { 0, 2 /* SIMPLEREGION */, 0, 0, (uint32_t)(wr[2] - wr[0]), (uint32_t)(wr[3] - wr[1]) };
    memcpy(d + W32K_DC_ATTR_VisRectRegion, vis, sizeof vis);
    return h;
}

/* GetDCEx's flags on a DC just made: its region (screen coordinates; 1: none) or update rectangle (screen
   coordinates; 0: none) intersected or excluded */
void gdi_dc_flags(uint64_t hdc, uint32_t flags, uint64_t hrgn, const int32_t *upd)
{
    struct gobj *dc = gobj_get(hdc, LO_DC);
    if (!dc || !dc->w)
        return;
    dc->dcx = flags | 0x80000000u;      /* (nonzero: GetDCEx's) */
    int32_t full[4], *wr = rc(dc->w, dc->client);
    dc_full(dc, full);
    struct rset *v = 0;
    if ((flags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN)) && hrgn > 1) {
        struct rset *r = region_get(hrgn);
        rs_offset(r, -wr[0], -wr[1]);
        struct rset *f = rs_rect(full);
        v = r && f ? rs_combine(f, r, (flags & DCX_INTERSECTRGN) ? RS_AND : RS_DIFF) : 0;
        rs_free(r);
        rs_free(f);
    }
    if (flags & (DCX_INTERSECTUPDATE | DCX_EXCLUDEUPDATE)) {
        int32_t u[4] = { 0, 0, 0, 0 };
        if (upd)
            u[0] = upd[0] - wr[0], u[1] = upd[1] - wr[1], u[2] = upd[2] - wr[0], u[3] = upd[3] - wr[1];
        struct rset *r = rs_rect(u), *f = v ? v : rs_rect(full);
        struct rset *n = r && f ? rs_combine(f, r, (flags & DCX_INTERSECTUPDATE) ? RS_AND : RS_DIFF) : 0;
        rs_free(r);
        rs_free(f);
        v = n;
    }
    rs_free(dc->vis);
    dc->vis = v;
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
            fprintf(stderr, "not:   GetPixel: dc %p attr %p window %#x\n", (void *)dc, (void *)a, dc ? dc->w : 0);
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

/* NtGdiSetPixel(hdc, x, y, colour): the colour set (as the device has it), CLR_INVALID outside */
void nt_gdi_set_pixel(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct target t;
    int32_t x = (int32_t)arg(c, 1), y = (int32_t)arg(c, 2);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    if (!a || target_of(dc, &t)) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    x += vo[0] - wo[0];
    y += vo[1] - wo[1];
    if (x + t.ox < t.clip[0] || y + t.oy < t.clip[1] || x + t.ox >= t.clip[2] || y + t.oy >= t.clip[3]) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    uint32_t p = to_px((uint32_t)arg(c, 3) & 0xFFFFFF);
    struct gobj *bm = dc->memory ? dc_bitmap(dc) : 0;
    if (bm && bm->bpp == 1)
        p = mono_of(p, 0xFFFFFF);
    struct guard g;
    guard_on(dc, &g);
    fill(&t, x, y, 1, 1, p);
    guard_off(&g);
    done_value(c, to_px(p));            /* (0x00RRGGBB and COLORREF: the same swap) */
}

/* NtGdiTransformPoints(hdc, in, out, count, mode): GdiDpToLp (0), GdiLpToDp (1), by the DC's origins (MM_TEXT) */
void nt_gdi_transform_points(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    int32_t n = (int32_t)arg(c, 3), mode = (int32_t)arg(c, 4);
    if (!a || n < 0 || n > 4096 || (mode != 0 && mode != 1)) {
        done_value(c, 0);
        return;
    }
    int32_t *pt = malloc((size_t)(n ? n : 1) * 8);
    if (!pt || (n && peek(c->q.pid, arg(c, 1), pt, (size_t)n * 8))) {
        free(pt);
        done_value(c, 0);
        return;
    }
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    int32_t dx = vo[0] - wo[0], dy = vo[1] - wo[1];
    for (int32_t i = 0; i < n; i++)
        pt[2 * i] += mode ? dx : -dx, pt[2 * i + 1] += mode ? dy : -dy;
    int bad = n && poke(c->q.pid, arg(c, 2), pt, (size_t)n * 8);
    free(pt);
    done_value(c, !bad);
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
    done_value(c, !(r[0] < r[2] && r[1] < r[3]) ? 1 /* NULLREGION */ : dc->rs ? 3 /* COMPLEXREGION */ : 2 /* SIMPLEREGION */);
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
    done_value(c, i < 21 ? stock[i] : 0);
}

/* NtGdiDeleteObjectApp(h): the caller's own (stock objects stay). A bitmap still selected into a DC lives on
   till it is let go (selected out, its DC deleted): comctl32's image lists delete theirs and then blit from the
   DC. */
static void deleted_unmapped(struct call *c, int64_t r)
{
    (void)r;
    done_value(c, c->v[0]);
}

static int bitmap_selected(uint64_t h)
{
    for (uint32_t i = 0; i < NGOBJ; i++)
        if (gobjs[i] && gobjs[i]->type == LO_DC && gobjs[i]->hbm == h)
            return 1;
    return 0;
}

/* a bitmap let go: freed if it was deleted meanwhile; replies v (unmapping a DIB section's memory first) */
static void bitmap_let_go(struct call *c, uint64_t h, uint64_t v)
{
    struct gobj *o = h ? gobjs[h & 0xFFFF] : 0;
    if (!o || o->type != LO_BITMAP || !o->doomed || bitmap_selected(h)) {
        done_value(c, v);
        return;
    }
    uint64_t size, bits = dib_memory(o, &size);
    gobj_free(h);
    if (bits) {
        c->v[0] = v;
        delegate(c, deleted_unmapped, L_munmap, bits, size, 0, 0, 0, 0);
        return;
    }
    done_value(c, v);
}

void nt_gdi_delete_object_app(struct call *c)
{
    uint64_t h = arg(c, 0);
    struct gobj *o = gobjs[h & 0xFFFF];
    if (!o || o->pid != c->q.pid || (h & GDI_HANDLE_STOCK) ||
        (uint16_t)(h >> 16) != *(uint16_t *)AREA(GE(h & 0xFFFF) + W32K_GDI_TABLE_ENTRY_FullUnique)) {
        done_value(c, (h & GDI_HANDLE_STOCK) ? 1 : 0);
        return;
    }
    if (o->type == LO_BITMAP && bitmap_selected(h)) {
        o->doomed = 1;
        done_value(c, 1);
        return;
    }
    if (o->type == LO_DC && o->hbm) {
        uint64_t hbm = o->hbm;
        gobj_free(h);
        bitmap_let_go(c, hbm, 1);
        return;
    }
    uint64_t size, bits = dib_memory(o, &size);
    gobj_free(h);
    if (bits) {                         /* (a DIB section's memory: the client's, given back) */
        c->v[0] = 1;
        delegate(c, deleted_unmapped, L_munmap, bits, size, 0, 0, 0, 0);
        return;
    }
    done_value(c, 1);
}

/* a process gone: its objects, its file */
void gdi_gone(int pid)
{
    font_gone(pid);                     /* (its own fonts: FR_PRIVATE's, memory's) */
    for (uint32_t i = 0; i < NGOBJ; i++)
        if (gobjs[i] && gobjs[i]->pid == pid) {
            memset(AREA(GE(i)), 0, W32K_GDI_TABLE_ENTRY_SIZE);
            free(gobjs[i]->lf);
            dib_free(gobjs[i]);
            path_free(gobjs[i]);
            free(gobjs[i]);
            gobjs[i] = 0;
        }
    struct gp *g = gp_of(pid);
    if (g) {
        if (g->file) {
            munmap(g->file, GDI_FILE_SIZE);
            free(g->view), free(g->fsh), free(g->vsh);
            g->fsh = g->vsh = 0;
        } else
            munmap(g->view, GDI_FILE_SIZE);
        if (!g->client)
            unlink(g->path);
        memset(g, 0, sizeof *g);
    }
}

/* ---- bitmaps, memory DCs, blits (BitBlt, StretchBlt, StretchDIBits, SetDIBitsToDevice) ----
   A bitmap's pixels are 32 bits (0x00RRGGBB) whatever it is; a monochrome one's are 0 or 0xFFFFFF, and
   blits convert as Windows does: monochrome to colour with the destination's text (0) and background (1)
   colours, colour to monochrome by the source's background colour (that colour 1, all else 0). */

static uint64_t bitmap_make(int pid, int32_t w, int32_t h, int bpp, int stock_obj)
{
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || (int64_t)w * h > (1 << 26))
        return 0;
    struct surf *s = calloc(1, sizeof *s);
    uint32_t *px = s ? calloc((size_t)w * (size_t)h, 4) : 0;
    struct gobj *o;
    uint64_t hb = px ? gobj_new(LO_BITMAP, pid, stock_obj, &o) : 0;
    if (!hb) {
        free(px);
        free(s);
        return 0;
    }
    s->width = w, s->height = h, s->px = px, s->fd = -1;
    o->bm = s;
    o->bpp = bpp == 1 ? 1 : 32;
    return hb;
}

static struct gobj *dc_bitmap(struct gobj *dc)
{
    struct gobj *b = dc->hbm ? gobj_get(dc->hbm, LO_BITMAP) : 0;
    return b && b->bm ? b : gobj_get(stock[20], LO_BITMAP);
}

static void dc_vis(struct gobj *dc, int32_t w, int32_t h)
{
    uint8_t *d = attr_ptr(dc->pid, dc->attr);
    uint32_t vis[6] = { 0, 2 /* SIMPLEREGION */, 0, 0, (uint32_t)w, (uint32_t)h };
    if (d)
        memcpy(d + W32K_DC_ATTR_VisRectRegion, vis, sizeof vis);
}

/* a DC on no window: the display's (OpenDC: draws nowhere) or a memory DC (its bitmap) */
static uint64_t dc_make(struct call *c, int memory, uint32_t htype)
{
    struct gobj *o;
    uint32_t a = attr_alloc(c->q.pid, W32K_DC_ATTR_SIZE);
    uint64_t h = a ? gobj_new(htype, c->q.pid, 0, &o) : 0;
    if (!h) {
        attr_free(c->q.pid, a);
        return 0;
    }
    o->type = LO_DC;
    o->memory = memory;
    gobj_attr(h, o, a);
    uint8_t *d = attr_ptr(c->q.pid, a);
    *(uint64_t *)(d + W32K_DC_ATTR_hbrush) = stock[0];
    *(uint64_t *)(d + W32K_DC_ATTR_hpen) = stock[7];
    *(uint32_t *)(d + W32K_DC_ATTR_crBackgroundClr) = 0xFFFFFF;
    *(uint32_t *)(d + W32K_DC_ATTR_crForegroundClr) = 0;
    *(uint32_t *)(d + W32K_DC_ATTR_crBrushClr) = 0xFFFFFF;
    *(uint32_t *)(d + W32K_DC_ATTR_iMapMode) = 1;
    *(uint64_t *)(d + W32K_DC_ATTR_hlfntNew) = stock[13];
    *(uint32_t *)(d + W32K_DC_ATTR_lBkMode) = 2;
    d[W32K_DC_ATTR_jBkMode] = 2;
    if (memory)
        dc_vis(o, 1, 1);
    else
        dc_vis(o, (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet), (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4));
    return h;
}

static uint64_t dc_plain(struct call *c, int memory)
{
    return dc_make(c, memory, LO_DC);
}

/* a printer DC (0137): the paper from the DEVMODE (dmPaperSize, dmOrientation; else A4 upright) at NOT_PRINT_DPI
   dots an inch (300), a white page */
static uint64_t dc_printer(struct call *c)
{
    uint8_t dm[80] = { 0 };
    int land = 0, paper = 9;
    if (arg(c, 1) && !peek(c->q.pid, arg(c, 1), dm, sizeof dm)) {
        uint32_t fields = *(uint32_t *)(dm + 72);       /* (DEVMODEW: dmFields, dmOrientation, dmPaperSize) */
        if (fields & 1)
            land = *(int16_t *)(dm + 76) == 2;
        if (fields & 2)
            paper = *(int16_t *)(dm + 78);
    }
    int dpi = getenv("NOT_PRINT_DPI") ? atoi(getenv("NOT_PRINT_DPI")) : 300;
    if (dpi < 72 || dpi > 600)
        dpi = 300;
    double win = 210 / 25.4, hin = 297 / 25.4;          /* (DMPAPER_A4, and what is not known) */
    if (paper == 1)
        win = 8.5, hin = 11;                            /* DMPAPER_LETTER */
    else if (paper == 5)
        win = 8.5, hin = 14;                            /* DMPAPER_LEGAL */
    else if (paper == 8)
        win = 297 / 25.4, hin = 420 / 25.4;             /* DMPAPER_A3 */
    else if (paper == 11)
        win = 148 / 25.4, hin = 210 / 25.4;             /* DMPAPER_A5 */
    int32_t w = (int32_t)(win * dpi + 0.5), h = (int32_t)(hin * dpi + 0.5);
    if (land) {
        int32_t t = w;
        w = h, h = t;
    }
    struct prdc *p = calloc(1, sizeof *p);
    uint64_t page = p ? bitmap_make(c->q.pid, w, h, 32, 0) : 0;
    uint64_t hdc = page ? dc_make(c, 1, LO_ALTDC) : 0;
    struct gobj *o = hdc ? gobj_get(hdc, LO_DC) : 0, *b = page ? gobj_get(page, LO_BITMAP) : 0;
    if (!o || !b) {
        if (page)
            gobj_free(page);
        if (hdc)
            gobj_free(hdc);
        free(p);
        return 0;
    }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++)
        b->bm->px[i] = 0xFFFFFF;
    p->w = w, p->h = h, p->dpi = dpi, p->page = page;
    o->prn = p;
    o->hbm = page;
    dc_vis(o, w, h);
    return hdc;
}

/* NtGdiOpenDCW(device, devmode, output, type, display, hspool, umpd): the display's DC (user32's cursors and icons
   are made against it); with a spooler handle and not the display, a printer's (gdi32's printer DCs: 0137) */
void nt_gdi_open_dcw(struct call *c)
{
    /* (display: a BOOL, 32 bits: its register's upper half is junk) */
    done_value(c, !(uint32_t)arg(c, 4) && arg(c, 5) ? dc_printer(c) : dc_plain(c, 0));
}

/* where a printer DC's document is written for gdi32's EndDoc: system32\spool\PRINTERS\not-HDC.pdf */
static void prn_path(uint64_t hdc, char *out, size_t n)
{
    const char *r = getenv("NOT_ROOT");
    snprintf(out, n, "%s/c/ReactOS/system32/spool/PRINTERS/not-%08x.pdf", r ? r : "/usr/lib/not", (uint32_t)hdc);
}

static struct gobj *prn_dc(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    return dc && dc->prn ? dc : 0;
}

/* NtGdiStartDoc(hdc, docinfo, banding, job): a new document; no banding (the whole page at once) */
void nt_gdi_start_doc(struct call *c)
{
    struct gobj *dc = prn_dc(c);
    if (!dc) {
        done_value(c, 0);
        return;
    }
    prdoc_free(dc->prn->doc);
    dc->prn->doc = prdoc_new(dc->prn->w, dc->prn->h, dc->prn->dpi);
    uint32_t no = 0;
    if (arg(c, 2))
        poke(c->q.pid, arg(c, 2), &no, 4);
    done_value(c, dc->prn->doc ? 1 : 0);
}

/* NtGdiStartPage(hdc): the page white again */
void nt_gdi_start_page(struct call *c)
{
    struct gobj *dc = prn_dc(c), *b = dc && dc->prn->doc ? gobj_get(dc->prn->page, LO_BITMAP) : 0;
    if (b)
        for (size_t i = 0; i < (size_t)dc->prn->w * (size_t)dc->prn->h; i++)
            b->bm->px[i] = 0xFFFFFF;
    done_value(c, b ? 1 : 0);
}

/* NtGdiEndPage(hdc): the page added to the document */
void nt_gdi_end_page(struct call *c)
{
    struct gobj *dc = prn_dc(c), *b = dc && dc->prn->doc ? gobj_get(dc->prn->page, LO_BITMAP) : 0;
    done_value(c, b && !prdoc_page(dc->prn->doc, b->bm->px) ? 1 : 0);
}

/* NtGdiEndDoc(hdc): the document written (prn_path), for gdi32's EndDoc to send to the job */
void nt_gdi_end_doc(struct call *c)
{
    struct gobj *dc = prn_dc(c);
    char path[512];
    prn_path(arg(c, 0), path, sizeof path);
    int ok = dc && dc->prn->doc && !prdoc_finish(dc->prn->doc, path);
    if (dc) {
        prdoc_free(dc->prn->doc);
        dc->prn->doc = 0;
    }
    done_value(c, ok);
}

/* NtGdiAbortDoc(hdc): the document dropped */
void nt_gdi_abort_doc(struct call *c)
{
    struct gobj *dc = prn_dc(c);
    if (dc) {
        prdoc_free(dc->prn->doc);
        dc->prn->doc = 0;
    }
    done_value(c, dc ? 1 : 0);
}

/* NtGdiCreateCompatibleDC(hdc): a memory DC, the 1x1 monochrome bitmap in it */
void nt_gdi_create_compatible_dc(struct call *c)
{
    done_value(c, dc_plain(c, 1));
}

/* NtGdiSaveDC(hdc): its state kept; the level (1 the first) */
void nt_gdi_save_dc(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    struct dcsave *d = a && dc->nsaves < 1024 ? calloc(1, sizeof *d) : 0;
    if (!d) {
        done_value(c, 0);
        return;
    }
    memcpy(d->attr, a, sizeof d->attr);
    d->clipped = dc->clipped;
    memcpy(d->cliprect, dc->cliprect, 16);
    d->rs = dc->rs ? rs_copy(dc->rs) : 0;
    d->hbm = dc->hbm;
    d->next = dc->saves;
    dc->saves = d;
    done_value(c, (uint64_t)++dc->nsaves);
}

/* NtGdiRestoreDC(hdc, level): back to the state kept at that level (negative: that many back), those after it
   dropped */
void nt_gdi_restore_dc(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    int32_t level = (int32_t)arg(c, 1);
    if (a && level < 0)
        level = dc->nsaves + 1 + level;
    if (!a || level < 1 || level > dc->nsaves) {
        done_value(c, 0);
        return;
    }
    while (dc->nsaves > level) {
        struct dcsave *d = dc->saves;
        dc->saves = d->next, dc->nsaves--;
        dcsave_free(d);
    }
    struct dcsave *d = dc->saves;
    dc->saves = d->next, dc->nsaves--;
    memcpy(a, d->attr, sizeof d->attr);
    uint32_t *dirty = (uint32_t *)(a + W32K_DC_ATTR_ulDirty_);     /* (new to gdi32's caches: all dirty, its
                                                                       text metrics no longer known) */
    *dirty = (*dirty | 0x1F | 0x700 | 0x3000 | 0x600000) & ~0x40u;
    clip_set(dc, d->clipped ? d->cliprect : 0);
    dc->rs = d->rs, d->rs = 0;
    if (dc->memory && (!d->hbm || gobj_get(d->hbm, LO_BITMAP)))
        dc->hbm = d->hbm;
    dcsave_free(d);
    done_value(c, 1);
}

/* NtGdiSelectBitmap(hdc, hbm): the one it had */
void nt_gdi_select_bitmap(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC), *b = gobj_get(arg(c, 1), LO_BITMAP);
    if (!dc || !dc->memory || !b || !b->bm || (b->pid && b->pid != c->q.pid)) {
        done_value(c, 0);
        return;
    }
    uint64_t old = dc->hbm ? dc->hbm : stock[20];
    dc->hbm = arg(c, 1) == stock[20] ? 0 : arg(c, 1);
    dc_vis(dc, b->bm->width, b->bm->height);
    /* (DC_DIBSECTION in DC_ATTR, as win32k keeps it: gdi32 batches no text and no PatBlt for a DC drawing into a
       DIB section, whose bits the program reads straight after. Without it Qt 5's glyphs, each drawn by
       ExtTextOut into a DIB section and read back as its alpha, stayed in the batch: VLC's menus had no text) */
    uint8_t *a = attr_ptr(dc->pid, dc->attr);
    if (a) {
        uint32_t *dirty = (uint32_t *)(a + W32K_DC_ATTR_ulDirty_);
        *dirty = b->dib ? *dirty | 0x4000u : *dirty & ~0x4000u;
    }
    bitmap_let_go(c, old, old);
}

/* NtGdiGetDCforBitmap(hbm): the memory DC it is selected into, 0 when none (user32's CopyImage, some toolkits) */
void nt_gdi_get_dc_for_bitmap(struct call *c)
{
    uint64_t hbm = arg(c, 0);
    if (gobj_get(hbm, LO_BITMAP))
        for (uint32_t i = 16; i < NGOBJ; i++) {
            struct gobj *o = gobjs[i];
            if (o && o->type == LO_DC && o->memory && o->hbm == hbm) {
                done_value(c, (uint64_t)*(uint16_t *)AREA(GE(i) + W32K_GDI_TABLE_ENTRY_FullUnique) << 16 | i);
                return;
            }
        }
    done_value(c, 0);
}

/* NtGdiGetDCObject-like: a DC's colours and origin */
struct dcinfo { int32_t ox, oy; uint32_t fg, bg, brush; int mono; };

static uint32_t mono_of(uint32_t px, uint32_t bg)
{
    return px == bg ? 0xFFFFFF : 0;
}

static int dc_info(struct gobj *dc, struct dcinfo *i)
{
    uint8_t *a = attr_ptr(dc->pid, dc->attr);
    if (!a)
        return -1;
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    i->ox = vo[0] - wo[0], i->oy = vo[1] - wo[1];
    i->fg = to_px(*(uint32_t *)(a + W32K_DC_ATTR_crForegroundClr));
    i->bg = to_px(*(uint32_t *)(a + W32K_DC_ATTR_crBackgroundClr));
    uint32_t br = brush_color(*(uint64_t *)(a + W32K_DC_ATTR_hbrush), *(uint32_t *)(a + W32K_DC_ATTR_crBrushClr));
    i->brush = br == ~0u ? 0 : to_px(br);
    struct gobj *bm = dc->memory ? dc_bitmap(dc) : 0;
    i->mono = bm && bm->bpp == 1;
    return 0;
}

/* a raster operation's result (rop3: its index byte) on pattern, source and destination, bit by bit */
static uint32_t rop3(uint8_t r, uint32_t p, uint32_t s, uint32_t d)
{
    if (r == 0xCC)
        return s;
    uint32_t res = 0;
    for (int i = 0; i < 8; i++)
        if (r >> i & 1)
            res |= ((i & 4) ? p : ~p) & ((i & 2) ? s : ~s) & ((i & 1) ? d : ~d);
    return res & 0xFFFFFF;
}

/* a source of pixels: a bitmap (mono: convert it) or a DIB decoded */
struct img {
    const uint32_t *px;                 /* a bitmap's (else 0) */
    const uint8_t *a;                   /* (its alpha, if it has: AlphaBlend's) */
    int w, h, mono;
    uint32_t bg;                        /* (a colour source's background: to monochrome by it) */
    const uint8_t *bits;                /* a DIB's */
    size_t stride;
    int bpp, topdown, bitfields;
    uint32_t pal[256], masks[3], ncolors;
};

/* a 32-bit DIB's fourth bytes are its alpha: BI_RGB, or BI_BITFIELDS with the standard masks (the top byte left
   free: comctl32's toolbar strips, V4 headers with an alpha mask) */
static int img_alpha_bytes(const struct img *g)
{
    return g->bpp == 32 && (!g->bitfields || (g->masks[0] == 0xFF0000 && g->masks[1] == 0xFF00 && g->masks[2] == 0xFF));
}


static uint32_t mask_chan(uint32_t v, uint32_t m)
{
    if (!m)
        return 0;
    int sh = __builtin_ctz(m);
    uint32_t x = (v & m) >> sh, max = m >> sh;
    return max ? x * 255 / max : 0;
}

static uint32_t img_px(const struct img *g, int x, int y)
{
    if (g->px)
        return g->px[(size_t)y * (size_t)g->w + (size_t)x] & 0xFFFFFF;
    const uint8_t *row = g->bits + (size_t)(g->topdown ? y : g->h - 1 - y) * g->stride;
    switch (g->bpp) {
    case 1: return g->pal[row[x >> 3] >> (7 - (x & 7)) & 1];
    case 4: return g->pal[row[x >> 1] >> ((x & 1) ? 0 : 4) & 15];
    case 8: return g->pal[row[x]];
    case 16: {
        uint32_t v = row[2 * x] | (uint32_t)row[2 * x + 1] << 8;
        if (g->bitfields)
            return mask_chan(v, g->masks[0]) << 16 | mask_chan(v, g->masks[1]) << 8 | mask_chan(v, g->masks[2]);
        return mask_chan(v, 0x7C00) << 16 | mask_chan(v, 0x3E0) << 8 | mask_chan(v, 0x1F);
    }
    case 24: return (uint32_t)row[3 * x + 2] << 16 | (uint32_t)row[3 * x + 1] << 8 | row[3 * x];
    case 32: {
        uint32_t v = row[4 * x] | (uint32_t)row[4 * x + 1] << 8 | (uint32_t)row[4 * x + 2] << 16 | (uint32_t)row[4 * x + 3] << 24;
        if (g->bitfields)
            return mask_chan(v, g->masks[0]) << 16 | mask_chan(v, g->masks[1]) << 8 | mask_chan(v, g->masks[2]);
        return v & 0xFFFFFF;
    }
    }
    return 0;
}

/* the blit: destination rectangle (logical, the DC's origin applied) from the source rectangle, stretched
   (nearest), through rop; sdc: the source DC's info (0: a DIB's own colours) */
/* a source's alpha: has it any (a bitmap's plane; a 32-bit DIB's fourth bytes, not all 0), and at x,y */
static int img_has_alpha(const struct img *g)
{
    if (g->px)
        return g->a != 0;
    if (!g->bits || !img_alpha_bytes(g))
        return 0;
    for (int y = 0; y < g->h; y++) {
        const uint8_t *row = g->bits + (size_t)y * g->stride;
        for (int x = 0; x < g->w; x++)
            if (row[4 * x + 3])
                return 1;
    }
    return 0;
}

static uint8_t img_alpha(const struct img *g, int x, int y)
{
    if (g->px)
        return g->a[(size_t)y * (size_t)g->w + (size_t)x];
    return g->bits[(size_t)(g->topdown ? y : g->h - 1 - y) * g->stride + 4 * (size_t)x + 3];
}

static int blit_in(struct gobj *dc, int32_t dx, int32_t dy, int32_t dw, int32_t dh, const struct img *src, int32_t sx,
                   int32_t sy, int32_t sw, int32_t sh, uint32_t rop, const struct dcinfo *sdc)
{
    struct target t;
    struct dcinfo di;
    if (dc_info(dc, &di) || target_of(dc, &t))
        return 0;
    if (dw < 0)
        dx += dw, dw = -dw;
    if (dh < 0)
        dy += dh, dh = -dh;
    if (!dw || !dh)
        return 1;
    uint8_t r = (uint8_t)(rop >> 16);
    int uses_s = ((r >> 2) ^ r) & 0x33, uses_p = ((r >> 4) ^ r) & 0x0F;
    if (uses_s && (!src || sw <= 0 || sh <= 0))
        return 0;
    uint32_t p = di.mono ? mono_of(di.brush, 0xFFFFFF) : di.brush;
    /* (SRCCOPY into a bitmap: the source's alpha with it, as Windows keeps a 32-bit pixel's fourth byte) */
    int alpha = 0;
    if (rop == 0xCC0020 && dc->memory && !di.mono && src && !src->mono) {
        if (img_has_alpha(src))
            alpha = t.s->a || (t.s->a = calloc((size_t)t.s->width * (size_t)t.s->height, 1)) ? 1 : 0;
        else if (t.s->a)
            alpha = 2;                  /* (opaque over it) */
    }
    int32_t x0 = t.ox + di.ox + dx, y0 = t.oy + di.oy + dy, x1 = x0 + dw, y1 = y0 + dh;
    int32_t cx0 = x0 < t.clip[0] ? t.clip[0] : x0, cy0 = y0 < t.clip[1] ? t.clip[1] : y0;
    int32_t cx1 = x1 > t.clip[2] ? t.clip[2] : x1, cy1 = y1 > t.clip[3] ? t.clip[3] : y1;
    if (rop == 0xCC0020 && src && !src->mono && !di.mono && sw == dw && sh == dh && alpha != 1 &&
        (src->px || (src->bits && src->bpp == 32 && !src->bitfields))) {
        /* (the common case, a same-size SRCCOPY from a colour surface or a 32-bit BI_RGB DIB's bits (StretchDIBits,
           SetDIBitsToDevice): whole rows, no ROP, no scaling) */
        int32_t a = cx0 > x0 - sx ? cx0 : x0 - sx, b = cx1 < x0 - sx + src->w ? cx1 : x0 - sx + src->w;   /* (in the source) */
        for (int32_t y = cy0; y < cy1 && a < b; y++) {
            int32_t yy = sy + (y - y0);
            if (yy < 0 || yy >= src->h)
                continue;
            uint32_t *row = t.s->px + (size_t)y * (size_t)t.s->width;
            if (src->px) {
                const uint32_t *from = src->px + (size_t)yy * (size_t)src->w + (size_t)(sx - x0);
                for (int32_t x = a; x < b; x++)
                    row[x] = from[x] & 0xFFFFFF;
            } else {                            /* (a client's bits, not aligned perhaps: by bytes) */
                const uint8_t *from = src->bits + (size_t)(src->topdown ? yy : src->h - 1 - yy) * src->stride;
                for (int32_t x = a; x < b; x++) {
                    uint32_t v;
                    memcpy(&v, from + 4 * (size_t)(x - (x0 - sx)), 4);
                    row[x] = v & 0xFFFFFF;
                }
            }
            if (alpha == 2)
                memset(t.s->a + (size_t)y * (size_t)t.s->width + (size_t)a, 255, (size_t)(b - a));
        }
        int32_t d[4] = { cx0, cy0, cx1, cy1 };
        if (cx0 < cx1 && cy0 < cy1)
            display_damage(t.top, d);
        return 1;
    }
    for (int32_t y = cy0; y < cy1; y++) {
        int32_t yy = sy + (int32_t)((int64_t)(y - y0) * sh / dh);
        uint32_t *row = t.s->px + (size_t)y * (size_t)t.s->width;
        for (int32_t x = cx0; x < cx1; x++) {
            uint32_t s = 0;
            if (uses_s) {
                int32_t xx = sx + (int32_t)((int64_t)(x - x0) * sw / dw);
                if (xx < 0 || yy < 0 || xx >= src->w || yy >= src->h)
                    continue;               /* (outside the source: left as it is) */
                s = img_px(src, xx, yy);
                if (src->mono && !di.mono)
                    s = s ? di.bg : di.fg;
                else if (!src->mono && di.mono)
                    s = mono_of(s, sdc ? sdc->bg : 0xFFFFFF);
            }
            (void)uses_p;
            row[x] = rop3(r, p, s, row[x] & 0xFFFFFF);
            if (alpha)
                t.s->a[(size_t)y * (size_t)t.s->width + (size_t)x] =
                    alpha == 1 ? img_alpha(src, sx + (int32_t)((int64_t)(x - x0) * sw / dw), yy) : 255;
        }
    }
    int32_t d[4] = { cx0, cy0, cx1, cy1 };
    if (cx0 < cx1 && cy0 < cy1)
        display_damage(t.top, d);
    return 1;
}

static int blit(struct gobj *dc, int32_t dx, int32_t dy, int32_t dw, int32_t dh, const struct img *src, int32_t sx,
                int32_t sy, int32_t sw, int32_t sh, uint32_t rop, const struct dcinfo *sdc)
{
    struct guard g;
    guard_on(dc, &g);
    int r = blit_in(dc, dx, dy, dw, dh, src, sx, sy, sw, sh, rop, sdc);
    guard_off(&g);
    return r;
}

/* the screen as a source (the desktop window's DC: GetDC(0)): NOT's visible top-level windows over the
   desktop's own pixels, bottom to top, as they stand in NOT (the host's own windows aren't NOT's to read) */
static uint32_t *screen_px;
static size_t screen_n;

static const uint32_t *screen_compose(uint32_t desk, const struct surf *base)
{
    size_t n = (size_t)base->width * (size_t)base->height;
    if (n > screen_n) {
        uint32_t *p = realloc(screen_px, n * 4);
        if (!p)
            return base->px;
        screen_px = p, screen_n = n;
    }
    memcpy(screen_px, base->px, n * 4);
    uint32_t list[512];
    int k = 0;
    for (uint64_t ch = A64(desk + W32K_WND_spwndChild); ch && k < 512; ch = A64(OFF(ch) + W32K_WND_spwndNext))
        list[k++] = OFF(ch);
    int32_t *dr = rc(desk, 0);
    while (k--) {                       /* (the list is topmost first: drawn last) */
        uint32_t w = list[k];
        struct surf *f = (A32(w + W32K_WND_style) & WS_VISIBLE_) ? surf_of(w, 0) : 0;
        if (!f || !f->px)
            continue;
        int32_t *r = rc(w, 0), x0 = r[0] - dr[0], y0 = r[1] - dr[1];
        for (int y = 0; y < f->height; y++) {
            int sy = y0 + y, a = x0 < 0 ? -x0 : 0, b = f->width;
            if (sy < 0 || sy >= base->height)
                continue;
            if (x0 + b > base->width)
                b = base->width - x0;
            if (a < b)
                memcpy(screen_px + (size_t)sy * base->width + x0 + a, f->px + (size_t)y * f->width + a, (size_t)(b - a) * 4);
        }
    }
    return screen_px;
}

/* a DC as a source: its pixels (a memory DC's bitmap, a window's surface at its origin; the screen's composed) */
static int dc_source(struct gobj *dc, struct img *g, int32_t *ox, int32_t *oy, struct dcinfo *si)
{
    struct target t;
    memset(g, 0, sizeof *g);
    if (dc_info(dc, si) || target_of(dc, &t))
        return -1;
    g->px = t.s->px, g->w = t.s->width, g->h = t.s->height, g->mono = si->mono, g->a = t.s->a;
    if (!dc->memory && dc->w && !A64(dc->w + W32K_WND_spwndParent))
        g->px = screen_compose(dc->w, t.s), g->a = 0;
    *ox = t.ox + si->ox, *oy = t.oy + si->oy;
    return 0;
}

/* a 32-bit DIB's fourth bytes kept as the bitmap's alpha, when any is not 0 (premultiplied, as AlphaBlend's
   AC_SRC_ALPHA has them); else none: opaque */
static void alpha_take(struct surf *s, const struct img *g)
{
    if (!g->bits || !img_alpha_bytes(g))
        return;
    int any = 0;
    for (int y = 0; y < g->h && !any; y++) {
        const uint8_t *row = g->bits + (size_t)(g->topdown ? y : g->h - 1 - y) * g->stride;
        for (int x = 0; x < g->w && !any; x++)
            any = row[4 * x + 3] != 0;
    }
    if (!any) {
        free(s->a);
        s->a = 0;
        return;
    }
    if (!s->a && !(s->a = calloc((size_t)s->width * (size_t)s->height, 1)))
        return;
    for (int y = 0; y < g->h && y < s->height; y++) {
        const uint8_t *row = g->bits + (size_t)(g->topdown ? y : g->h - 1 - y) * g->stride;
        for (int x = 0; x < g->w && x < s->width; x++)
            s->a[(size_t)y * (size_t)s->width + (size_t)x] = row[4 * x + 3];
    }
}

/* ---- AlphaBlend: the source over the destination by BLENDFUNCTION (SourceConstantAlpha; AC_SRC_ALPHA: the
   source's own alpha, premultiplied), stretched as StretchBlt; a destination with alpha gets the result's ---- */
static int alpha_in(struct gobj *dc, int32_t dx, int32_t dy, int32_t dw, int32_t dh, const struct img *src, int32_t sx,
                    int32_t sy, int32_t sw, int32_t sh, uint32_t bf)
{
    struct target t;
    struct dcinfo di;
    if (dc_info(dc, &di) || target_of(dc, &t) || !src || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0)
        return 0;
    uint32_t sca = bf >> 16 & 255;
    int per_px = (bf >> 24 & 1) != 0;   /* (AC_SRC_ALPHA) */
    int32_t x0 = t.ox + di.ox + dx, y0 = t.oy + di.oy + dy, x1 = x0 + dw, y1 = y0 + dh;
    int32_t cx0 = x0 < t.clip[0] ? t.clip[0] : x0, cy0 = y0 < t.clip[1] ? t.clip[1] : y0;
    int32_t cx1 = x1 > t.clip[2] ? t.clip[2] : x1, cy1 = y1 > t.clip[3] ? t.clip[3] : y1;
    for (int32_t y = cy0; y < cy1; y++) {
        int32_t yy = sy + (int32_t)((int64_t)(y - y0) * sh / dh);
        if (yy < 0 || yy >= src->h)
            continue;
        uint32_t *row = t.s->px + (size_t)y * (size_t)t.s->width;
        uint8_t *arow = t.s->a ? t.s->a + (size_t)y * (size_t)t.s->width : 0;
        for (int32_t x = cx0; x < cx1; x++) {
            int32_t xx = sx + (int32_t)((int64_t)(x - x0) * sw / dw);
            if (xx < 0 || xx >= src->w)
                continue;
            uint32_t s = img_px(src, xx, yy), d = row[x] & 0xFFFFFF, out = 0;
            uint32_t sa = per_px && src->a ? src->a[(size_t)yy * (size_t)src->w + (size_t)xx] : 255;
            uint32_t a = per_px ? sa * sca / 255 : sca;
            for (int k = 0; k < 24; k += 8) {
                uint32_t sc = s >> k & 255, dcc = d >> k & 255, v;
                if (per_px)                     /* (premultiplied: the source's colour already times its alpha) */
                    v = sc * sca / 255 + dcc * (255 - a) / 255;
                else
                    v = (sc * sca + dcc * (255 - sca)) / 255;
                out |= (v > 255 ? 255 : v) << k;
            }
            row[x] = out;
            if (arow)
                arow[x] = (uint8_t)(a + arow[x] * (255 - a) / 255);
        }
    }
    int32_t d[4] = { cx0, cy0, cx1, cy1 };
    if (cx0 < cx1 && cy0 < cy1)
        display_damage(t.top, d);
    return 1;
}

static int alpha_blend(struct gobj *dc, int32_t dx, int32_t dy, int32_t dw, int32_t dh, const struct img *src,
                       int32_t sx, int32_t sy, int32_t sw, int32_t sh, uint32_t bf)
{
    struct guard g;
    guard_on(dc, &g);
    int r = alpha_in(dc, dx, dy, dw, dh, src, sx, sy, sw, sh, bf);
    guard_off(&g);
    return r;
}

/* NtGdiAlphaBlend(hdcDst, x, y, cx, cy, hdcSrc, xs, ys, cxs, cys, BLENDFUNCTION, hcmXform) */
void nt_gdi_alpha_blend(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC), *sdc = gobj_get(arg(c, 5), LO_DC);
    struct img g;
    struct dcinfo si;
    int32_t ox = 0, oy = 0;
    if (!dc || !sdc || dc_source(sdc, &g, &ox, &oy, &si) || (uint8_t)arg(c, 10) != 0 /* AC_SRC_OVER */) {
        done_value(c, 0);
        return;
    }
    done_value(c, (uint64_t)alpha_blend(dc, (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3), (int32_t)arg(c, 4),
                                        &g, ox + (int32_t)arg(c, 6), oy + (int32_t)arg(c, 7), (int32_t)arg(c, 8),
                                        (int32_t)arg(c, 9), (uint32_t)arg(c, 10)));
}

/* an icon or cursor drawn (NtUserDrawIconEx's): its bitmaps (the alpha one, else the mask ANDed and the colour,
   or the mask's lower half, XORed), flags DI_MASK 1, DI_IMAGE 2; a brush first if given (flicker-free) */
int gdi_draw_icon(uint64_t hdc, int32_t x, int32_t y, int32_t cx, int32_t cy, uint64_t color, uint64_t mask,
                  uint64_t alpha, uint32_t flags, uint64_t hbr)
{
    struct gobj *dc = gobj_get(hdc, LO_DC);
    struct gobj *cb = color ? gobj_get(color, LO_BITMAP) : 0, *mb = mask ? gobj_get(mask, LO_BITMAP) : 0;
    struct gobj *ab = alpha ? gobj_get(alpha, LO_BITMAP) : 0;
    if (!dc || (!mb && !ab && !cb))
        return 0;
    if (hbr) {
        int32_t dx, dy;
        dc_org(dc, &dx, &dy);
        pat_blt(dc, x, y, cx, cy, PATCOPY, hbr, 0, dx, dy);
    }
    struct img g;
    if ((flags & 2) && ab && ab->bm->a && !(flags & 1 && !(flags & 2))) {
        memset(&g, 0, sizeof g);
        g.px = ab->bm->px, g.a = ab->bm->a, g.w = ab->bm->width, g.h = ab->bm->height;
        return alpha_blend(dc, x, y, cx, cy, &g, 0, 0, g.w, g.h, 255u << 16 | 1u << 24);
    }
    int32_t ih = mb ? (cb ? mb->bm->height : mb->bm->height / 2) : cb->bm->height;   /* (a monochrome icon: AND over XOR) */
    if ((flags & 1) && mb) {
        memset(&g, 0, sizeof g);        /* (its pixels black and white as they are: no colour conversion) */
        g.px = mb->bm->px, g.w = mb->bm->width, g.h = mb->bm->height;
        blit(dc, x, y, cx, cy, &g, 0, 0, g.w, ih, (flags & 2) ? 0x8800C6 /* SRCAND */ : 0xCC0020, 0);
    }
    if (flags & 2) {
        uint32_t rop = (flags & 1) && mb ? 0x660046 /* SRCINVERT */ : 0xCC0020 /* SRCCOPY */;
        memset(&g, 0, sizeof g);
        if (cb) {
            g.px = cb->bm->px, g.w = cb->bm->width, g.h = cb->bm->height;
            blit(dc, x, y, cx, cy, &g, 0, 0, g.w, g.h, rop, 0);
        } else if (mb) {
            g.px = mb->bm->px, g.w = mb->bm->width, g.h = mb->bm->height;
            blit(dc, x, y, cx, cy, &g, 0, ih, g.w, ih, rop, 0);
        }
    }
    return 1;
}

/* NtGdiBitBlt(hdcDst, x, y, cx, cy, hdcSrc, xs, ys, rop, crBack, fl) */
void nt_gdi_bit_blt(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC), *sdc = arg(c, 5) ? gobj_get(arg(c, 5), LO_DC) : 0;
    struct img g;
    struct dcinfo si;
    int32_t ox = 0, oy = 0;
    int have = sdc && !dc_source(sdc, &g, &ox, &oy, &si);
    int32_t w = (int32_t)arg(c, 3), h = (int32_t)arg(c, 4);
    if (verbose) {
        struct dcinfo di;
        int dok = dc && !dc_info(dc, &di);
        int32_t cx = ox + (int32_t)arg(c, 6) + w / 2, cy = oy + (int32_t)arg(c, 7) + h / 2;
        fprintf(stderr, "not:   BitBlt %#llx <- %#llx rop %#x %dx%d dst mono %d fg %#x bg %#x brush %#x; src %s mono %d bg %#x %dx%d centre %#x\n",
                (unsigned long long)(dc ? dc->hbm : 0), (unsigned long long)(sdc ? sdc->hbm : 0), (uint32_t)arg(c, 8), w, h, dok ? di.mono : -1, dok ? di.fg : 0, dok ? di.bg : 0, dok ? di.brush : 0,
                have ? "yes" : "no", have ? si.mono : -1, have ? si.bg : 0, have ? g.w : 0, have ? g.h : 0,
                have && cx >= 0 && cy >= 0 && cx < g.w && cy < g.h ? g.px[(size_t)cy * (size_t)g.w + (size_t)cx] : 0xDEAD);
    }
    done_value(c, dc && (uint64_t)blit(dc, (int32_t)arg(c, 1), (int32_t)arg(c, 2), w, h, have ? &g : 0,
                                       ox + (int32_t)arg(c, 6), oy + (int32_t)arg(c, 7), w, h, (uint32_t)arg(c, 8),
                                       have ? &si : 0));
}

/* NtGdiStretchBlt(hdcDst, x, y, cx, cy, hdcSrc, xs, ys, cxs, cys, rop, crBack) */
void nt_gdi_stretch_blt(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC), *sdc = arg(c, 5) ? gobj_get(arg(c, 5), LO_DC) : 0;
    struct img g;
    struct dcinfo si;
    int32_t ox = 0, oy = 0;
    int have = sdc && !dc_source(sdc, &g, &ox, &oy, &si);
    done_value(c, dc && (uint64_t)blit(dc, (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3), (int32_t)arg(c, 4),
                                       have ? &g : 0, ox + (int32_t)arg(c, 6), oy + (int32_t)arg(c, 7), (int32_t)arg(c, 8),
                                       (int32_t)arg(c, 9), (uint32_t)arg(c, 10), have ? &si : 0));
}

/* UpdateLayeredWindow's picture: hsrc's bits at (sx, sy) onto all of window w, as a SRCCOPY. NOT composes windows
   opaque, so the alpha and the colour key are not looked at (a premultiplied ARGB DIB's colours are its own); 1 drawn */
int gdi_layered_blit(struct call *c, uint32_t w, uint64_t hsrc, int32_t sx, int32_t sy)
{
    struct gobj *sdc = hsrc ? gobj_get(hsrc, LO_DC) : 0;
    struct img g;
    struct dcinfo si;
    int32_t ox = 0, oy = 0;
    if (!sdc || dc_source(sdc, &g, &ox, &oy, &si))
        return 0;
    uint64_t hdc = gdi_dc_make(c, w, 0);
    struct gobj *dc = hdc ? gobj_get(hdc, LO_DC) : 0;
    if (!dc)
        return 0;
    int32_t *wr = rc(w, 0), ww = wr[2] - wr[0], wh = wr[3] - wr[1];
    int r = blit(dc, 0, 0, ww, wh, &g, ox + sx, oy + sy, ww, wh, 0xCC0020 /* SRCCOPY */, &si);
    gobj_free(hdc);
    return r;
}

/* a BITMAPINFO's bytes (n of them, from its header on: masks, colour table) into g, its bits not; *at: where a
   packed DIB's bits start. need: the bytes it takes, as far as the first 40 tell (n < need: -1) */
static size_t dib_need(const uint8_t *hd)
{
    uint32_t size, comp, used;
    uint16_t bpp;
    memcpy(&size, hd, 4), memcpy(&bpp, hd + 14, 2), memcpy(&comp, hd + 16, 4), memcpy(&used, hd + 32, 4);
    if (size < 40 || size > 4096)
        return 0;
    if (comp == 3)                      /* (the masks: after a BITMAPINFOHEADER, inside a V4/V5 header: at 40 either way) */
        return size > 52 ? size : 52;
    if (bpp <= 8)
        return size + 4 * (used && used <= (1u << bpp) ? used : 1u << bpp);
    return size;
}

static int dib_parse(const uint8_t *p, size_t n, struct img *g, size_t *at)
{
    memset(g, 0, sizeof *g);
    size_t need = n >= 40 ? dib_need(p) : 0;
    if (!need || n < need)
        return -1;
    uint32_t size, comp, used;
    int32_t w, h;
    uint16_t bpp;
    memcpy(&size, p, 4), memcpy(&w, p + 4, 4), memcpy(&h, p + 8, 4), memcpy(&bpp, p + 14, 2), memcpy(&comp, p + 16, 4),
        memcpy(&used, p + 32, 4);
    if (w <= 0 || !h || w > 16384 || h > 16384 || h < -16384 ||
        (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) ||
        (comp != 0 && !(comp == 3 && (bpp == 16 || bpp == 32))))
        return -1;                      /* (RLE, JPEG, PNG: not here) */
    g->w = w, g->h = h < 0 ? -h : h, g->topdown = h < 0, g->bpp = bpp, g->bitfields = comp == 3;
    g->stride = (((size_t)w * (size_t)bpp + 31) / 32) * 4;
    if (g->bitfields)
        memcpy(g->masks, p + 40, 12);
    if (bpp <= 8) {
        g->ncolors = (uint32_t)(need - size) / 4;
        for (uint32_t i = 0; i < g->ncolors; i++) {
            uint32_t q;
            memcpy(&q, p + size + 4 * i, 4);
            g->pal[i] = q & 0xFFFFFF;   /* (RGBQUAD: blue, green, red, 0: 0x00RRGGBB as it lies) */
        }
    }
    if (at)                             /* (a colour table of biClrUsed before a deeper one's bits too) */
        *at = need + (bpp > 8 && used <= 256 ? 4 * (size_t)used : 0);
    return 0;
}

/* a DIB the caller holds (BITMAPINFO at info, its bits at bits): read in (free g->bits after) */
static int dib_header(struct call *c, uint64_t info, struct img *g)
{
    uint8_t hd[4096 + 1024];
    memset(g, 0, sizeof *g);
    if (!info || peek(c->q.pid, info, hd, 40))
        return -1;
    size_t need = dib_need(hd);
    if (!need || need > sizeof hd || (need > 40 && peek(c->q.pid, info + 40, hd + 40, need - 40)))
        return -1;
    return dib_parse(hd, need, g, 0);
}

/* ---- the clipboard's bitmaps (nt_win.c): CF_DIB made from a CF_BITMAP, and the other way ---- */

/* pixels (0x00RRGGBB, top row first) as a packed DIB (BITMAPINFOHEADER, 32 bits a pixel, bottom-up), malloc'd:
   *n its bytes */
uint8_t *gdi_pixels_dib(const uint32_t *px, int32_t w, int32_t ht, uint32_t *n)
{
    size_t bytes = 40 + (size_t)w * (size_t)ht * 4;
    uint8_t *d = w > 0 && ht > 0 ? calloc(1, bytes) : 0;
    if (!d)
        return 0;
    uint32_t hd[10] = { 40, (uint32_t)w, (uint32_t)ht, 1 | 32 << 16, 0, (uint32_t)(bytes - 40), 0, 0, 0, 0 };
    memcpy(d, hd, 40);
    for (int32_t y = 0; y < ht; y++)
        for (int32_t x = 0; x < w; x++) {
            uint32_t v = px[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFF;
            memcpy(d + 40 + ((size_t)(ht - 1 - y) * (size_t)w + (size_t)x) * 4, &v, 4);
        }
    *n = (uint32_t)bytes;
    return d;
}

/* a bitmap as such a packed DIB; 0: no bitmap */
uint8_t *gdi_bitmap_dib(uint64_t h, uint32_t *n)
{
    struct gobj *o = h ? gobj_get(h, LO_BITMAP) : 0;
    if (!o || !o->bm)
        return 0;
    return gdi_pixels_dib(o->bm->px, o->bm->width, o->bm->height, n);
}

/* a packed DIB's pixels (0x00RRGGBB, top row first), malloc'd; 0: not one NOT reads */
uint32_t *gdi_dib_pixels(const uint8_t *p, size_t n, int32_t *w, int32_t *h)
{
    struct img g;
    size_t at;
    if (dib_parse(p, n, &g, &at) || at > n || g.stride * (size_t)g.h > n - at)
        return 0;
    g.bits = p + at;
    uint32_t *px = malloc((size_t)g.w * (size_t)g.h * 4);
    for (int y = 0; px && y < g.h; y++)
        for (int x = 0; x < g.w; x++)
            px[(size_t)y * (size_t)g.w + (size_t)x] = img_px(&g, x, y);
    *w = g.w, *h = g.h;
    return px;
}

/* a packed DIB (n bytes) as a bitmap of the system's; 0: not one NOT reads */
uint64_t gdi_dib_bitmap(const uint8_t *p, size_t n)
{
    struct img g;
    size_t at;
    if (dib_parse(p, n, &g, &at) || at > n || g.stride * (size_t)g.h > n - at)
        return 0;
    g.bits = p + at;
    uint64_t hb = bitmap_make(0, g.w, g.h, 32, 0);
    struct gobj *o = hb ? gobj_get(hb, LO_BITMAP) : 0;
    if (!o)
        return 0;
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++)
            o->bm->px[(size_t)y * (size_t)g.w + (size_t)x] = img_px(&g, x, y);
    return hb;
}

/* (one of those let go: the clipboard emptied) */
void gdi_bitmap_drop(uint64_t h)
{
    struct gobj *o = h ? gobj_get(h, LO_BITMAP) : 0;
    if (o && bitmap_selected(h))
        o->doomed = 1;                  /* (freed when let go) */
    else if (o)
        gobj_free(h);
}

static int dib_read(struct call *c, uint64_t info, uint64_t bits, uint32_t max_bits, struct img *g)
{
    if (!bits || dib_header(c, info, g))
        return -1;
    size_t n = g->stride * (size_t)g->h;
    if (max_bits && n > max_bits)
        n = max_bits;
    uint8_t *b = calloc(1, g->stride * (size_t)g->h);
    if (!b || peek(c->q.pid, bits, b, n)) {
        free(b);
        return -1;
    }
    g->bits = b;
    return 0;
}

/* ---- DIB sections: the bits in the client's memory (it writes them itself), NOT's 32-bit copy in bm; at a
   call's first use (gobj_get) the client's bits are read in, before any client thread goes on
   (gdi_dibs_push, from not.c) what NOT changed is written back, in the DIB's own format ---- */

struct dib {
    int pid;
    uint64_t bits;                      /* the client's */
    size_t size;                        /* its bytes (stride * height) */
    struct img g;                       /* its format; g.bits: the bytes as last read (raw, while touched) */
    int touched;                        /* read in this call: written back before the client goes on */
    int32_t height;                     /* as created (negative: top-down) */
    uint64_t map, mapsize;              /* the client's mapping the bits lie in (an application's section's view:
                                           the bits at its offset in it) */
};

#define NTOUCH 256
static struct gobj *touched[NTOUCH];
static int ntouched;

static void dib_pull(struct gobj *o)
{
    struct dib *d = o->dib;
    if (d->touched)
        return;
    uint8_t *raw = malloc(d->size);
    if (!raw || peek(d->pid, d->bits, raw, d->size)) {
        free(raw);
        return;
    }
    d->g.bits = raw;
    if (d->g.bpp == 32 && !d->g.bitfields)    /* (32-bit BGRx, the usual: by rows, 0155) */
        for (int y = 0; y < d->g.h; y++) {
            const uint8_t *row = raw + (size_t)(d->g.topdown ? y : d->g.h - 1 - y) * d->g.stride;
            uint32_t *px = o->bm->px + (size_t)y * (size_t)d->g.w;
            memcpy(px, row, 4 * (size_t)d->g.w);
            for (int x = 0; x < d->g.w; x++)
                px[x] &= 0xFFFFFF;
        }
    else
        for (int y = 0; y < d->g.h; y++)
            for (int x = 0; x < d->g.w; x++)
                o->bm->px[(size_t)y * (size_t)d->g.w + (size_t)x] = img_px(&d->g, x, y);
    alpha_take(o->bm, &d->g);
    if (ntouched == NTOUCH)
        gdi_dibs_push();
    d->touched = 1;
    touched[ntouched++] = o;
}

/* a colour's nearest in a palette */
static uint32_t pal_index(const struct img *g, uint32_t p)
{
    uint32_t best = 0, bd = ~0u, n = g->ncolors ? g->ncolors : 1u << g->bpp;
    for (uint32_t i = 0; i < n && bd; i++) {
        int dr = (int)(g->pal[i] >> 16 & 255) - (int)(p >> 16 & 255), dg = (int)(g->pal[i] >> 8 & 255) - (int)(p >> 8 & 255),
            db = (int)(g->pal[i] & 255) - (int)(p & 255);
        uint32_t dd = (uint32_t)(dr * dr + dg * dg + db * db);
        if (dd < bd)
            bd = dd, best = i;
    }
    return best;
}

static uint32_t mask_put(uint32_t c8, uint32_t m)
{
    if (!m)
        return 0;
    int sh = __builtin_ctz(m);
    uint32_t max = m >> sh;
    return ((c8 * max + 127) / 255) << sh & m;
}

/* pixel x,y of the raw bytes set to p (0x00RRGGBB) */
static void raw_put(struct img *g, uint8_t *row, int x, uint32_t p)
{
    uint32_t r = p >> 16 & 255, gr = p >> 8 & 255, b = p & 255, v;
    switch (g->bpp) {
    case 1: v = pal_index(g, p); row[x >> 3] = (uint8_t)((row[x >> 3] & ~(0x80 >> (x & 7))) | (v & 1) << (7 - (x & 7))); break;
    case 4: v = pal_index(g, p);
        row[x >> 1] = (uint8_t)((x & 1) ? (row[x >> 1] & 0xF0) | (v & 15) : (row[x >> 1] & 0x0F) | (v & 15) << 4);
        break;
    case 8: row[x] = (uint8_t)pal_index(g, p); break;
    case 16:
        v = g->bitfields ? mask_put(r, g->masks[0]) | mask_put(gr, g->masks[1]) | mask_put(b, g->masks[2])
                         : mask_put(r, 0x7C00) | mask_put(gr, 0x3E0) | mask_put(b, 0x1F);
        row[2 * x] = (uint8_t)v, row[2 * x + 1] = (uint8_t)(v >> 8);
        break;
    case 24: row[3 * x] = (uint8_t)b, row[3 * x + 1] = (uint8_t)gr, row[3 * x + 2] = (uint8_t)r; break;
    case 32:
        if (g->bitfields) {
            v = mask_put(r, g->masks[0]) | mask_put(gr, g->masks[1]) | mask_put(b, g->masks[2]);
            memcpy(row + 4 * x, &v, 4);
        } else              /* (its fourth byte, alpha or nothing, as the client left it) */
            row[4 * x] = (uint8_t)b, row[4 * x + 1] = (uint8_t)gr, row[4 * x + 2] = (uint8_t)r;
        break;
    }
}

/* what NOT drew into the touched DIB sections: written back (only what changed) */
void gdi_dibs_push(void)
{
    for (int i = 0; i < ntouched; i++) {
        struct gobj *o = touched[i];
        struct dib *d = o->dib;
        uint8_t *raw = (uint8_t *)d->g.bits;
        int changed = 0;
        int fast = raw && d->g.bpp == 32 && !d->g.bitfields;  /* (32-bit BGRx, the usual: by rows, 0155) */
        for (int y = 0; fast && y < d->g.h; y++) {
            uint32_t *row = (uint32_t *)(raw + (size_t)(d->g.topdown ? y : d->g.h - 1 - y) * d->g.stride);
            const uint32_t *px = o->bm->px + (size_t)y * (size_t)d->g.w;
            const uint8_t *a = o->bm->a ? o->bm->a + (size_t)y * (size_t)d->g.w : 0;
            for (int x = 0; x < d->g.w; x++) {
                /* (the fourth byte: the alpha plane's when there is one, else as the client left it, as raw_put) */
                uint32_t v = (px[x] & 0xFFFFFF) | (a ? (uint32_t)a[x] << 24 : row[x] & 0xFF000000u);
                if (row[x] != v)
                    row[x] = v, changed = 1;
            }
        }
        for (int y = 0; !fast && y < d->g.h && raw; y++) {
            uint8_t *row = raw + (size_t)(d->g.topdown ? y : d->g.h - 1 - y) * d->g.stride;
            for (int x = 0; x < d->g.w; x++) {
                uint32_t p = o->bm->px[(size_t)y * (size_t)d->g.w + (size_t)x] & 0xFFFFFF;
                if (img_px(&d->g, x, y) != p)
                    raw_put(&d->g, row, x, p), changed = 1;
                if (o->bm->a && img_alpha_bytes(&d->g)) {   /* (its alpha: the fourth bytes, as the next
                                                                          pull takes them back) */
                    uint8_t a = o->bm->a[(size_t)y * (size_t)d->g.w + (size_t)x];
                    if (row[4 * x + 3] != a)
                        row[4 * x + 3] = a, changed = 1;
                }
            }
        }
        if (changed)
            poke(d->pid, d->bits, raw, d->size);
        if (verbose && changed)
            fprintf(stderr, "not:   DIB section %dx%d pushed\n", d->g.w, d->g.h);
        free(raw);
        d->g.bits = 0;
        d->touched = 0;
    }
    ntouched = 0;
}

/* a DIB section's memory in the client (0: none), its mapped size */
static uint64_t dib_memory(struct gobj *o, uint64_t *size)
{
    *size = o->dib ? o->dib->mapsize : 0;
    return o->dib ? o->dib->map : 0;
}

/* NtGdiGetDIBitsInternal(hdc, hbm, start scan, scans, bits, bmi, usage, max bits, max info): the bitmap's pixels
   in the format bmi asks for (its biBitCount 0: only the header filled in; no bits: the header and the colours) */
void nt_gdi_get_dibits_internal(struct call *c)
{
    struct gobj *b = gobj_get(arg(c, 1), LO_BITMAP);
    uint64_t info = arg(c, 5), bits = arg(c, 4);
    uint32_t start = (uint32_t)arg(c, 2), scans = (uint32_t)arg(c, 3), maxbits = (uint32_t)arg(c, 7);
    uint8_t hd[40];
    if (!b || !b->bm || !info || peek(c->q.pid, info, hd, sizeof hd) || *(uint32_t *)hd < 12) {
        done_value(c, 0);
        return;
    }
    int W = b->bm->width, H = b->bm->height;
    int bpp = *(uint16_t *)(hd + 14);
    uint32_t comp = *(uint32_t *)(hd + 16);
    if (!bpp) {                         /* (the bitmap's own format, told) */
        bpp = b->dib ? b->dib->g.bpp : b->bpp;
        *(int32_t *)(hd + 4) = W;
        *(int32_t *)(hd + 8) = H;
        *(uint16_t *)(hd + 12) = 1;
        *(uint16_t *)(hd + 14) = (uint16_t)bpp;
        *(uint32_t *)(hd + 16) = 0;
        *(uint32_t *)(hd + 20) = (uint32_t)((((size_t)W * (size_t)bpp + 31) / 32) * 4 * (size_t)H);
        *(uint32_t *)(hd + 32) = 0;
        done_value(c, poke(c->q.pid, info, hd, *(uint32_t *)hd < 40 ? 12 : 40) ? 0 : 1);
        return;
    }
    if ((bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) || (comp != 0 && comp != 3)) {
        done_value(c, 0);
        return;
    }
    int32_t hh = *(int32_t *)(hd + 8);
    struct img g;
    memset(&g, 0, sizeof g);
    g.w = W, g.h = H, g.bpp = bpp, g.topdown = hh < 0, g.bitfields = comp == 3;
    g.stride = (((size_t)W * (size_t)bpp + 31) / 32) * 4;
    if (g.bitfields) {
        uint32_t m16[3] = { 0xF800, 0x7E0, 0x1F }, m32[3] = { 0xFF0000, 0xFF00, 0xFF };
        memcpy(g.masks, bpp == 16 ? m16 : m32, 12);
    }
    if (bpp <= 8) {                     /* (the colours: the DIB section's own, else the standard ones) */
        g.ncolors = 1u << bpp;
        if (b->dib && b->dib->g.bpp == bpp)
            memcpy(g.pal, b->dib->g.pal, sizeof g.pal), g.ncolors = b->dib->g.ncolors ? b->dib->g.ncolors : g.ncolors;
        else if (bpp == 1)
            g.pal[0] = 0, g.pal[1] = 0xFFFFFF;
        else if (bpp == 4) {
            static const uint32_t vga[16] = { 0, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0x808080,
                                              0xC0C0C0, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
            memcpy(g.pal, vga, sizeof vga);
        } else
            for (uint32_t i = 0; i < 256; i++)  /* (a 6x6x6 cube, then greys) */
                g.pal[i] = i < 216 ? (i / 36 * 51) << 16 | (i / 6 % 6 * 51) << 8 | (i % 6 * 51)
                                   : ((i - 216) * 255 / 39) * 0x010101u;
    }
    *(uint32_t *)(hd + 20) = (uint32_t)(g.stride * (size_t)H);
    if (*(uint32_t *)hd >= 40)
        poke(c->q.pid, info, hd, 40);
    uint32_t hs = *(uint32_t *)hd, maxinfo = (uint32_t)arg(c, 8);
    if (verbose)
        fprintf(stderr, "not:   GetDIBits: bitmap %dx%d, asked %d bpp, header %u, max bits %u, max info %u, scans %u\n",
                W, H, bpp, hs, maxbits, maxinfo, scans);
    /* (the table, its masks: only as far as max info lets, the caller's BITMAPINFO's own size, gdi32's count) */
    if (bpp <= 8 && (uint32_t)arg(c, 6) == 0) {    /* DIB_RGB_COLORS: the table after the header */
        uint32_t q[256], n = g.ncolors;
        if (maxinfo && maxinfo > hs && (maxinfo - hs) / 4 < n)
            n = (maxinfo - hs) / 4;
        else if (maxinfo && maxinfo <= hs)
            n = 0;
        for (uint32_t i = 0; i < n; i++)
            q[i] = g.pal[i];
        if (n)
            poke(c->q.pid, info + hs, q, n * 4);
    } else if (g.bitfields && hs == 40 && (!maxinfo || maxinfo >= 52))
        poke(c->q.pid, info + 40, g.masks, 12);
    if (!bits) {
        done_value(c, (uint64_t)H);
        return;
    }
    if (start >= (uint32_t)H) {
        done_value(c, 0);
        return;
    }
    if (scans > (uint32_t)H - start)
        scans = (uint32_t)H - start;
    if (maxbits && (size_t)scans * g.stride > maxbits)
        scans = (uint32_t)(maxbits / g.stride);
    uint8_t *out = calloc(scans ? scans : 1, g.stride);
    if (!out) {
        done_value(c, 0);
        return;
    }
    for (uint32_t i = 0; i < scans; i++) {      /* (buffer row i: scan start+i, from the bottom unless top-down) */
        int y = g.topdown ? (int)(start + i) : H - 1 - (int)(start + i);
        for (int x = 0; x < W; x++)
            raw_put(&g, out + (size_t)i * g.stride, x, b->bm->px[(size_t)y * (size_t)W + (size_t)x] & 0xFFFFFF);
        if (b->bm->a && img_alpha_bytes(&g))    /* (its alpha in the fourth bytes) */
            for (int x = 0; x < W; x++)
                out[(size_t)i * g.stride + 4 * (size_t)x + 3] = b->bm->a[(size_t)y * (size_t)W + (size_t)x];
    }
    int bad = scans && poke(c->q.pid, bits, out, (size_t)scans * g.stride);
    free(out);
    done_value(c, bad ? 0 : scans);
}

static void dib_free(struct gobj *o)
{
    if (!o->dib)
        return;
    for (int i = 0; i < ntouched; i++)
        if (touched[i] == o) {
            touched[i] = touched[--ntouched];
            break;
        }
    free((void *)o->dib->g.bits);
    free(o->dib);
    o->dib = 0;
}

static void dibsection_failed(struct call *c, int64_t r)
{
    (void)r;
    done_value(c, 0);
}

/* NtGdiCreateDIBSection(hdc, section, offset, bmi, usage, header size, fl, colour space, void **bits): its memory
   mapped in the client: anonymous, or the application's section's view at offset (a file's: shared with the
   file; one backed by the pagefile: anonymous, as NtMapViewOfSection's, one view not shared with another yet) */
static void dibsection_mapped(struct call *c, int64_t r)
{
    struct dib *d = c->p;
    c->p = 0;
    if (r < 0 || (uint64_t)r >= (uint64_t)-4096) {
        free(d);
        done_value(c, 0);
        return;
    }
    uint64_t hb = bitmap_make(c->q.pid, d->g.w, d->g.h, 32, 0);
    struct gobj *b = hb ? gobjs[hb & 0xFFFF] : 0;
    if (!b) {
        free(d);
        delegate(c, dibsection_failed, L_munmap, (uint64_t)r, c->v[0], 0, 0, 0, 0);
        return;
    }
    d->map = (uint64_t)r, d->mapsize = c->v[0];
    d->bits = (uint64_t)r + c->v[1];
    b->dib = d;
    if (arg(c, 8))
        poke(c->q.pid, arg(c, 8), &d->bits, 8);
    done_value(c, hb);
}

void nt_gdi_create_dib_section(struct call *c)
{
    struct dib *d = calloc(1, sizeof *d);
    int32_t hd[3];
    struct handle *s = arg(c, 1) ? handle_get(c->q.pid, arg(c, 1), H_SECTION) : 0;
    if (!d || dib_header(c, arg(c, 3), &d->g) || peek(c->q.pid, arg(c, 3), hd, sizeof hd) ||
        (arg(c, 1) && (!s || s->x[0]))) {       /* (a section: a data one) */
        free(d);
        done_value(c, 0);
        return;
    }
    d->pid = c->q.pid;
    d->size = d->g.stride * (size_t)d->g.h;
    d->height = hd[2];
    uint64_t off = s ? (uint32_t)arg(c, 2) : 0;
    if (s && off + d->size > s->x[1]) {         /* (beyond the section's end) */
        free(d);
        done_value(c, 0);
        return;
    }
    c->p = d;
    c->v[1] = off & 0xFFF;                      /* (the bits' place in the view's first page) */
    c->v[0] = (c->v[1] + d->size + 0xFFF) & ~(uint64_t)0xFFF;
    if (s && s->x[3] != (uint64_t)-1)
        delegate(c, dibsection_mapped, L_mmap, 0, c->v[0], PROT_READ | PROT_WRITE, MAP_SHARED, s->x[3],
                 off & ~(uint64_t)0xFFF);
    else
        delegate(c, dibsection_mapped, L_mmap, 0, c->v[0], PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                 (uint64_t)-1, 0);
}

/* NtGdiStretchDIBitsInternal(hdc, xd, yd, cxd, cyd, xs, ys, cxs, cys, bits, bmi, usage, rop, maxinfo, maxbits, xform):
   the scan lines drawn */
void nt_gdi_stretch_dibits_internal(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct img g;
    if (!dc || dib_read(c, arg(c, 10), arg(c, 9), (uint32_t)arg(c, 14), &g)) {
        done_value(c, 0);
        return;
    }
    /* (the source rectangle counts from the DIB's bottom left, as Windows: a bottom-up DIB's ys is from below) */
    int32_t ys = (int32_t)arg(c, 6), cys = (int32_t)arg(c, 8);
    if (!g.topdown)
        ys = g.h - ys - cys;
    int ok = blit(dc, (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3), (int32_t)arg(c, 4), &g,
                  (int32_t)arg(c, 5), ys, (int32_t)arg(c, 7), cys, (uint32_t)arg(c, 12), 0);
    if (verbose) {
        struct gobj *b = dc->memory ? dc_bitmap(dc) : 0;
        int32_t sx = (int32_t)arg(c, 5) + (int32_t)arg(c, 7) / 2, sy = ys + cys / 2;
        int32_t dx = (int32_t)arg(c, 1) + (int32_t)arg(c, 3) / 2, dy = (int32_t)arg(c, 2) + (int32_t)arg(c, 4) / 2;
        fprintf(stderr, "not:   StretchDIBits -> %#llx %dx%d (dib %d) at %d,%d %dx%d rop %#x: src %dbpp %dx%d centre %#x, dst centre %#x\n",
                (unsigned long long)dc->hbm, b ? b->bm->width : 0, b ? b->bm->height : 0, b && b->dib ? 1 : 0,
                (int32_t)arg(c, 1), (int32_t)arg(c, 2), (int32_t)arg(c, 3), (int32_t)arg(c, 4), (uint32_t)arg(c, 12),
                g.bpp, g.w, g.h, sx >= 0 && sy >= 0 && sx < g.w && sy < g.h ? img_px(&g, sx, sy) : 0xDEAD,
                b && dx >= 0 && dy >= 0 && dx < b->bm->width && dy < b->bm->height ? b->bm->px[(size_t)dy * (size_t)b->bm->width + (size_t)dx] : 0xDEAD);
    }
    free((void *)g.bits);
    done_value(c, ok ? (uint64_t)(cys < 0 ? -cys : cys) : 0);
}

/* NtGdiSetDIBitsToDeviceInternal(hdc, xd, yd, cx, cy, xs, ys, start scan, scans, bits, bmi, usage, maxbits, maxinfo,
   transform, xform): the scans set */
void nt_gdi_set_dibits_to_device_internal(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct img g;
    if (!dc || dib_read(c, arg(c, 10), arg(c, 9), (uint32_t)arg(c, 12), &g)) {
        done_value(c, 0);
        return;
    }
    int32_t cx = (int32_t)arg(c, 3), cy = (int32_t)arg(c, 4), ys = (int32_t)arg(c, 6);
    uint32_t start = (uint32_t)arg(c, 7), scans = (uint32_t)arg(c, 8);
    if (!g.topdown) {                   /* (the scans given: start..start+scans from the bottom) */
        int32_t full = g.h;
        g.h = (int32_t)scans < full ? (int32_t)scans : full;
        ys = g.h - (ys - (int32_t)start) - cy;
    }
    int ok = blit(dc, (int32_t)arg(c, 1), (int32_t)arg(c, 2), cx, cy, &g, (int32_t)arg(c, 5), ys, cx, cy,
                  0x00CC0020u /* SRCCOPY */, 0);
    free((void *)g.bits);
    done_value(c, ok ? scans : 0);
}

/* a copy of a bitmap (GetIconInfo's: win32k hands out copies, the caller deletes them) */
uint64_t gdi_bitmap_copy(int pid, uint64_t h)
{
    struct gobj *o = h ? gobj_get(h, LO_BITMAP) : 0;
    if (!o || !o->bm)
        return 0;
    uint64_t hc = bitmap_make(pid, o->bm->width, o->bm->height, o->bpp, 0);
    struct gobj *n = hc ? gobj_get(hc, LO_BITMAP) : 0;
    if (n && n->bm) {
        memcpy(n->bm->px, o->bm->px, (size_t)o->bm->width * (size_t)o->bm->height * 4);
        if (o->bm->a && (n->bm->a = malloc((size_t)o->bm->width * (size_t)o->bm->height)))
            memcpy(n->bm->a, o->bm->a, (size_t)o->bm->width * (size_t)o->bm->height);
    }
    return hc;
}

/* NtGdiCreateBitmap(cx, cy, planes, bpp, bits): its rows WORD-aligned, top-down */
void nt_gdi_create_bitmap(struct call *c)
{
    int32_t w = (int32_t)arg(c, 0), h = (int32_t)arg(c, 1);
    int bpp = (int)((uint32_t)arg(c, 2) * (uint32_t)arg(c, 3));
    if (w == 0 || h == 0) {
        done_value(c, stock[20]);
        return;
    }
    uint64_t hb = bitmap_make(c->q.pid, w, h, bpp, 0);
    struct gobj *b = hb ? gobj_get(hb, LO_BITMAP) : 0;
    if (b && arg(c, 4) && (bpp == 1 || bpp == 16 || bpp == 24 || bpp == 32)) {
        struct img g;
        memset(&g, 0, sizeof g);
        g.w = w, g.h = h, g.topdown = 1, g.bpp = bpp;
        g.stride = (((size_t)w * (size_t)bpp + 15) / 16) * 2;
        g.pal[0] = 0, g.pal[1] = 0xFFFFFF;
        uint8_t *bits = malloc(g.stride * (size_t)h);
        if (bits && !peek(c->q.pid, arg(c, 4), bits, g.stride * (size_t)h)) {
            g.bits = bits;
            for (int32_t y = 0; y < h; y++)
                for (int32_t x = 0; x < w; x++)
                    b->bm->px[(size_t)y * (size_t)w + (size_t)x] = img_px(&g, x, y);
            alpha_take(b->bm, &g);
        }
        free(bits);
    }
    done_value(c, hb);
}

/* a bitmap's bits as GetBitmapBits and SetBitmapBits have them: rows WORD-aligned, top-down, in its own depth (a DIB
   section's: 1, 16 as 5-5-5, 24 or 32; others 32) */
static int bitmap_bits_bpp(const struct gobj *b)
{
    int bpp = b->dib ? b->dib->g.bpp : b->bpp;
    return bpp == 1 || bpp == 16 || bpp == 24 ? bpp : 32;
}

/* NtGdiGetBitmapBits(hbm, cb, bits): up to cb bytes of its bits (bits 0: their size) */
void nt_gdi_get_bitmap_bits(struct call *c)
{
    struct gobj *b = gobj_get(arg(c, 0), LO_BITMAP);
    if (!b || !b->bm) {
        done_value(c, 0);
        return;
    }
    int bpp = bitmap_bits_bpp(b);
    int32_t w = b->bm->width, h = b->bm->height;
    size_t stride = (((size_t)w * (size_t)bpp + 15) / 16) * 2, total = stride * (size_t)h;
    uint32_t cb = (uint32_t)arg(c, 1);
    if (!arg(c, 2)) {
        done_value(c, total);
        return;
    }
    size_t n = cb < total ? cb : total;
    uint8_t *out = calloc(1, total ? total : 1);
    if (!out) {
        done_value(c, 0);
        return;
    }
    for (int32_t y = 0; y < h; y++) {
        uint8_t *row = out + (size_t)y * stride;
        const uint32_t *px = b->bm->px + (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; x++) {
            uint32_t v = px[x] & 0xFFFFFF, r = v >> 16, g = v >> 8 & 0xFF, bl = v & 0xFF;
            switch (bpp) {
            case 1:
                if (r + g + bl >= 384)  /* (white: 1, as a monochrome bitmap's background) */
                    row[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
                break;
            case 16: {
                uint32_t q = (r >> 3) << 10 | (g >> 3) << 5 | bl >> 3;
                row[2 * x] = (uint8_t)q, row[2 * x + 1] = (uint8_t)(q >> 8);
                break;
            }
            case 24:
                row[3 * x] = (uint8_t)bl, row[3 * x + 1] = (uint8_t)g, row[3 * x + 2] = (uint8_t)r;
                break;
            default:
                row[4 * x] = (uint8_t)bl, row[4 * x + 1] = (uint8_t)g, row[4 * x + 2] = (uint8_t)r;
            }
        }
    }
    int bad = poke(c->q.pid, arg(c, 2), out, n);
    free(out);
    done_value(c, bad ? 0 : n);
}

/* NtGdiSetBitmapBits(hbm, cb, bits): its bits from cb bytes (whole rows), as GetBitmapBits gives them */
void nt_gdi_set_bitmap_bits(struct call *c)
{
    struct gobj *b = gobj_get(arg(c, 0), LO_BITMAP);
    if (!b || !b->bm || !arg(c, 2)) {
        done_value(c, 0);
        return;
    }
    struct img g;
    memset(&g, 0, sizeof g);
    g.bpp = bitmap_bits_bpp(b);
    g.w = b->bm->width, g.topdown = 1;
    g.stride = (((size_t)g.w * (size_t)g.bpp + 15) / 16) * 2;
    g.pal[0] = 0, g.pal[1] = 0xFFFFFF;
    size_t cb = (uint32_t)arg(c, 1), rows = g.stride ? cb / g.stride : 0;
    g.h = (int32_t)(rows < (size_t)b->bm->height ? rows : (size_t)b->bm->height);
    uint8_t *bits = g.h > 0 ? malloc(g.stride * (size_t)g.h) : 0;
    if (!bits || peek(c->q.pid, arg(c, 2), bits, g.stride * (size_t)g.h)) {
        free(bits);
        done_value(c, 0);
        return;
    }
    g.bits = bits;
    for (int32_t y = 0; y < g.h; y++)
        for (int32_t x = 0; x < g.w; x++)
            b->bm->px[(size_t)y * (size_t)g.w + (size_t)x] = img_px(&g, x, y);
    free(bits);
    done_value(c, g.stride * (size_t)g.h);
}

/* NtGdiCreateCompatibleBitmap(hdc, cx, cy): as the DC's (a memory DC with a monochrome bitmap in it: monochrome) */
void nt_gdi_create_compatible_bitmap(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    int32_t w = (int32_t)arg(c, 1), h = (int32_t)arg(c, 2);
    if (!dc) {
        done_value(c, 0);
        return;
    }
    if (!w || !h) {
        done_value(c, stock[20]);
        return;
    }
    struct gobj *cur = dc->memory ? dc_bitmap(dc) : 0;
    done_value(c, bitmap_make(c->q.pid, w, h, cur && cur->bpp == 1 ? 1 : 32, 0));
}

/* NtGdiExtGetObjectW(h, count, buffer): a bitmap's BITMAP (bmType, size, bytes a row, planes, bits a pixel, bmBits) */
/* GetObject for fonts (LOGFONTW: as asked), pens (LOGPEN), brushes (LOGBRUSH); 1: answered */
static int get_object_other(struct call *c)
{
    uint8_t out[96] = { 0 };
    uint32_t size = 0, n = (uint32_t)arg(c, 1);
    struct gobj *o;
    if ((o = gobj_get(arg(c, 0), LO_FONT)) && o->lf) {
        memcpy(out, o->lf, 92);
        size = 92;
    } else if ((o = gobj_get(arg(c, 0), LO_PEN))) {
        *(uint32_t *)out = (uint32_t)(o->color == ~0u ? 5 /* PS_NULL */ : o->pen_style);
        *(int32_t *)(out + 4) = o->pen_width;
        *(uint32_t *)(out + 12) = o->color == ~0u ? 0 : o->color;
        size = 16;
    } else if ((o = gobj_get(arg(c, 0), LO_BRUSH))) {
        *(uint32_t *)out = o->color == ~0u ? 1 /* BS_NULL */ : 0 /* BS_SOLID */;
        *(uint32_t *)(out + 4) = o->color == ~0u ? 0 : o->color;
        size = w32k_wow(c->q.pid) ? 12 : 16;   /* (LOGBRUSH's lbHatch: a ULONG_PTR) */
    } else
        return 0;
    if (!arg(c, 2)) {
        done_value(c, size);
        return 1;
    }
    if (n > size)
        n = size;
    done_value(c, poke(c->q.pid, arg(c, 2), out, n) ? 0 : n);
    return 1;
}

void nt_gdi_ext_get_object_w(struct call *c)
{
    struct gobj *b = gobj_get(arg(c, 0), LO_BITMAP);
    uint32_t n = (uint32_t)arg(c, 1);
    if ((!b || !b->bm) && get_object_other(c))
        return;
    if (!b || !b->bm) {
        done_value(c, 0);
        return;
    }
    uint8_t bm[104] = { 0 };            /* BITMAP, then (a DIB section's) DIBSECTION's rest */
    size_t full = 32;
    *(int32_t *)(bm + 4) = b->bm->width;
    *(int32_t *)(bm + 8) = b->bm->height;
    *(int32_t *)(bm + 12) = ((b->bm->width * b->bpp + 15) / 16) * 2;
    *(uint16_t *)(bm + 16) = 1;
    *(uint16_t *)(bm + 18) = (uint16_t)b->bpp;
    if (b->dib) {
        struct dib *d = b->dib;
        *(int32_t *)(bm + 12) = (int32_t)d->g.stride;
        *(uint16_t *)(bm + 18) = (uint16_t)d->g.bpp;
        *(uint64_t *)(bm + 24) = d->bits;
        *(uint32_t *)(bm + 32) = 40;    /* dsBmih */
        *(int32_t *)(bm + 36) = d->g.w;
        *(int32_t *)(bm + 40) = d->height;
        *(uint16_t *)(bm + 44) = 1;
        *(uint16_t *)(bm + 46) = (uint16_t)d->g.bpp;
        *(uint32_t *)(bm + 48) = d->g.bitfields ? 3 : 0;
        *(uint32_t *)(bm + 52) = (uint32_t)d->size;
        *(uint32_t *)(bm + 64) = d->g.bpp <= 8 ? d->g.ncolors : 0;
        if (d->g.bitfields)
            memcpy(bm + 72, d->g.masks, 12);
        if (n >= (w32k_wow(c->q.pid) ? 84u : sizeof bm))  /* (DIBSECTION asked for: all of it; else BITMAP) */
            full = sizeof bm;
    }
    uint8_t *out = bm;
    uint8_t b32[84];
    if (w32k_wow(c->q.pid)) {           /* (a 32-bit program's: i386's BITMAP, 24 bytes, bmBits at 20; DIBSECTION's 84:
                                           dsBmih at 24, dsBitfields at 64, dshSection at 76, dsOffset at 80) */
        memset(b32, 0, sizeof b32);
        memcpy(b32, bm, 20);
        memcpy(b32 + 20, bm + 24, 4);
        memcpy(b32 + 24, bm + 32, 52);
        memcpy(b32 + 76, bm + 88, 4);
        memcpy(b32 + 80, bm + 96, 4);
        out = b32;
        full = full == sizeof bm ? 84 : 24;
    }
    if (!arg(c, 2)) {
        done_value(c, full);
        return;
    }
    if (n > full)
        n = (uint32_t)full;
    done_value(c, poke(c->q.pid, arg(c, 2), out, n) ? 0 : n);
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

/* a printer DC's GetDeviceCaps: the page all printable (no margins), dpi dots an inch both ways */
static int64_t prn_cap(const struct prdc *p, int32_t i)
{
    switch (i) {
    case 0: return 0x4000;              /* DRIVERVERSION */
    case 2: return 2;                   /* TECHNOLOGY: DT_RASPRINTER */
    case 4: return p->w * 254 / (p->dpi * 10);  /* HORZSIZE (mm) */
    case 6: return p->h * 254 / (p->dpi * 10);  /* VERTSIZE */
    case 8: case 110: case 118: return p->w;    /* HORZRES, PHYSICALWIDTH, DESKTOPHORZRES */
    case 10: case 111: case 117: return p->h;   /* VERTRES, PHYSICALHEIGHT, DESKTOPVERTRES */
    case 12: return 24;                 /* BITSPIXEL */
    case 14: return 1;                  /* PLANES */
    case 24: return -1;                 /* NUMCOLORS */
    case 38: return 0x1 | 0x8 | 0x80 | 0x200 | 0x800 | 0x2000;   /* RASTERCAPS, as the display's */
    case 40: case 42: return p->dpi;    /* ASPECTX, ASPECTY */
    case 44: return p->dpi * 1414 / 1000;   /* ASPECTXY */
    case 88: case 90: return p->dpi;    /* LOGPIXELSX, LOGPIXELSY */
    case 108: return 24;                /* COLORRES */
    default: return 0;                  /* (PHYSICALOFFSETX/Y, SCALINGFACTORX/Y: 0) */
    }
}

/* NtGdiGetDeviceCapsAll(hdc, devcaps): gdi32's cache of a printer DC's caps (DEVCAPS: ULONGs in this order) */
void nt_gdi_get_device_caps_all(struct call *c)
{
    struct gobj *dc = prn_dc(c);
    static const int32_t idx[] = { 0, 2, -1, -1, 4, 6, 8, 10, 12, 14, -2, -2, 24, 38, 40, 42, 44, 88, 90, -1, 108,
                                   110, 111, 112, 113, -1, -1, 118, 117, -1, -1, -1, -1, -1, -1, -1 };
    uint32_t caps[36] = { 0 };
    if (!dc || !arg(c, 1)) {
        done_value(c, 0);
        return;
    }
    for (int k = 0; k < 36; k++)
        caps[k] = idx[k] >= 0 ? (uint32_t)prn_cap(dc->prn, idx[k]) : idx[k] == -2 ? (uint32_t)-1 : 0;
    caps[2] = caps[4] * 1000, caps[3] = caps[5] * 1000;     /* (ulHorzSizeM, ulVertSizeM: micrometres) */
    done_value(c, poke(c->q.pid, arg(c, 1), caps, sizeof caps) ? 0 : 1);
}

/* NtGdiGetDeviceCaps(hdc, index): the display's (a memory DC with a monochrome bitmap: 1 bit a pixel) */
void nt_gdi_get_device_caps(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    int32_t i = (int32_t)arg(c, 1), sx = (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet),
            sy = (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4);
    struct gobj *bm = dc && dc->memory ? dc_bitmap(dc) : 0;
    int64_t v = 0;
    if (dc && dc->prn) {
        done_value(c, (uint64_t)prn_cap(dc->prn, i));
        return;
    }
    switch (i) {
    case 0: v = 0x4000; break;          /* DRIVERVERSION */
    case 2: v = 1; break;               /* TECHNOLOGY: DT_RASDISPLAY */
    case 4: v = sx * 254 / 960; break;  /* HORZSIZE (mm, at 96 dpi) */
    case 6: v = sy * 254 / 960; break;  /* VERTSIZE */
    case 8: case 118: v = sx; break;    /* HORZRES, DESKTOPHORZRES */
    case 10: case 117: v = sy; break;   /* VERTRES, DESKTOPVERTRES */
    case 12: v = bm && bm->bpp == 1 ? 1 : 32; break;   /* BITSPIXEL */
    case 14: v = 1; break;              /* PLANES */
    case 24: v = -1; break;             /* NUMCOLORS (more than a palette) */
    case 38: v = 0x1 | 0x8 | 0x80 | 0x200 | 0x800 | 0x2000; break;   /* RASTERCAPS: BITBLT, BITMAP64, DI_BITMAP, DIBTODEV, STRETCHBLT, STRETCHDIB */
    case 40: case 42: v = 36; break;    /* ASPECTX, ASPECTY */
    case 44: v = 51; break;             /* ASPECTXY */
    case 88: case 90: v = host_dpi; break;      /* LOGPIXELSX, LOGPIXELSY: the host's (nt_hostset.c, 0117) */
    case 108: v = 24; break;            /* COLORRES */
    case 116: v = 60; break;            /* VREFRESH */
    case 26: case 28: case 30: case 32: case 34: case 36:   /* the curve, line, polygon, text, clip caps: (later) */
    default: v = 0; break;
    }
    done_value(c, dc ? (uint64_t)v : 0);
}

/* NtGdiCreateDIBitmapInternal(hdc, cx, cy, init, bits, bmi, usage, maxinfo, maxbits, fl, xform): a bitmap as the
   DC's (none, or monochrome: monochrome), set from the DIB if init (CBM_INIT) */
void nt_gdi_create_dibitmap_internal(struct call *c)
{
    struct gobj *dc = arg(c, 0) ? gobj_get(arg(c, 0), LO_DC) : 0;
    struct gobj *cur = dc && dc->memory ? dc_bitmap(dc) : 0;
    int32_t w = (int32_t)arg(c, 1), h = (int32_t)arg(c, 2);
    int mono = !(arg(c, 3) & 2) && (!dc || (cur && cur->bpp == 1));     /* (flag 2: a 32-bit one whatever the DC) */
    uint64_t hb = bitmap_make(c->q.pid, w, h, mono ? 1 : 32, 0);
    struct gobj *b = hb ? gobj_get(hb, LO_BITMAP) : 0;
    struct img g;
    if (b && (arg(c, 3) & 4 /* CBM_INIT */) && !dib_read(c, arg(c, 5), arg(c, 4), (uint32_t)arg(c, 8), &g)) {
        for (int32_t y = 0; y < h && y < g.h; y++)
            for (int32_t x = 0; x < w && x < g.w; x++) {
                uint32_t p = img_px(&g, x, y);
                b->bm->px[(size_t)y * (size_t)w + (size_t)x] = mono ? mono_of(p, 0xFFFFFF) : p;
            }
        if (!mono)
            alpha_take(b->bm, &g);
        free((void *)g.bits);
    }
    done_value(c, hb);
}

/* ---- lines and shapes: pens (CreatePen, ExtCreatePen), LineTo (from DC_ATTR's current position, which gdi32's
   MoveToEx sets), Rectangle, Ellipse, PolyPolyDraw (polylines, polygons: ALTERNATE or WINDING), with the DC's
   ROP2 ---- */

/* NtGdiCreatePen(style, width, colour, brush) */
void nt_gdi_create_pen(struct call *c)
{
    struct gobj *o;
    uint64_t h = gobj_new(LO_PEN, c->q.pid, 0, &o);
    if (h) {
        o->pen_style = (int)(arg(c, 0) & 0xF);
        o->pen_width = (int)(int32_t)arg(c, 1);
        o->color = o->pen_style == 5 /* PS_NULL */ ? ~0u : (uint32_t)arg(c, 2) & 0xFFFFFF;
    }
    done_value(c, h);
}

/* NtGdiExtCreatePen(style, width, brush style, colour, hatch, client hatch, user styles, styles, DIB size,
   old style, brush): a solid colour's pen (the geometric ones' brushes: their colour) */
void nt_gdi_ext_create_pen(struct call *c)
{
    struct gobj *o;
    uint64_t h = gobj_new(LO_PEN, c->q.pid, 0, &o);
    if (h) {
        o->pen_style = (int)(arg(c, 0) & 0xF);
        o->pen_width = (int)(int32_t)arg(c, 1);
        o->color = o->pen_style == 5 || arg(c, 2) == 1 /* BS_NULL */ ? ~0u : (uint32_t)arg(c, 3) & 0xFFFFFF;
    }
    done_value(c, h);
}

struct pen { uint32_t color; int style, width, rop2; };

/* a DC's pen (null: color ~0u) and brush (~0u: none), its ROP2 */
static int dc_tools(struct gobj *dc, struct pen *p, uint32_t *brush, struct dcinfo *di)
{
    uint8_t *a = attr_ptr(dc->pid, dc->attr);
    if (!a || dc_info(dc, di))
        return -1;
    uint64_t hp = *(uint64_t *)(a + W32K_DC_ATTR_hpen);
    struct gobj *po = gobj_get(hp, LO_PEN);
    p->color = hp == stock[19] ? *(uint32_t *)(a + W32K_DC_ATTR_crPenClr) : po ? po->color : 0;
    p->style = po ? po->pen_style : 0;
    p->width = po && po->pen_width > 1 ? po->pen_width : 1;
    p->rop2 = a[W32K_DC_ATTR_jROP2] ? a[W32K_DC_ATTR_jROP2] : 13 /* R2_COPYPEN */;
    if (p->color != ~0u)
        p->color = to_px(p->color);
    uint32_t b = brush_color(*(uint64_t *)(a + W32K_DC_ATTR_hbrush), *(uint32_t *)(a + W32K_DC_ATTR_crBrushClr));
    *brush = b == ~0u ? ~0u : to_px(b);
    if (di->mono) {
        if (p->color != ~0u)
            p->color = mono_of(p->color, 0xFFFFFF);
        if (*brush != ~0u)
            *brush = mono_of(*brush, 0xFFFFFF);
    }
    return 0;
}

static uint32_t rop2(int r, uint32_t p, uint32_t d)
{
    if (r == 13)
        return p;
    uint32_t res = 0, k = (uint32_t)(r - 1) & 15;
    for (int i = 0; i < 4; i++)
        if (k >> i & 1)
            res |= ((i & 2) ? p : ~p) & ((i & 1) ? d : ~d);
    return res & 0xFFFFFF;
}

struct canvas { struct target t; int32_t ox, oy, box[4]; struct guard g; };    /* (box: what changed, for the backend) */

static void plot(struct canvas *v, int32_t x, int32_t y, uint32_t color, int r2)
{
    x += v->ox, y += v->oy;
    if (x < v->t.clip[0] || y < v->t.clip[1] || x >= v->t.clip[2] || y >= v->t.clip[3])
        return;
    uint32_t *d = &v->t.s->px[(size_t)y * (size_t)v->t.s->width + (size_t)x];
    *d = rop2(r2, color, *d & 0xFFFFFF);
    if (x < v->box[0]) v->box[0] = x;
    if (y < v->box[1]) v->box[1] = y;
    if (x + 1 > v->box[2]) v->box[2] = x + 1;
    if (y + 1 > v->box[3]) v->box[3] = y + 1;
}

static void hspan(struct canvas *v, int32_t x0, int32_t x1, int32_t y, uint32_t color, int r2)
{
    for (int32_t x = x0; x < x1; x++)
        plot(v, x, y, color, r2);
}

static int canvas_of(struct gobj *dc, struct canvas *v, struct dcinfo *di)
{
    if (target_of(dc, &v->t))
        return -1;
    guard_on(dc, &v->g);
    v->ox = v->t.ox + di->ox, v->oy = v->t.oy + di->oy;
    v->box[0] = v->box[1] = INT32_MAX, v->box[2] = v->box[3] = INT32_MIN;
    return 0;
}

static void canvas_done(struct canvas *v)
{
    guard_off(&v->g);
    if (v->box[0] < v->box[2])
        display_damage(v->t.top, v->box);
}

/* a line, its last point not drawn (as Windows); the pen's dashes (cosmetic: by pixel), its width (squares) */
static void line(struct canvas *v, int32_t x0, int32_t y0, int32_t x1, int32_t y1, const struct pen *p, int *phase)
{
    static const uint8_t pat[][6] = { { 0 }, { 18, 6 }, { 3, 3 }, { 9, 6, 3, 6 }, { 9, 3, 3, 3, 3, 3 } };
    if (p->color == ~0u)
        return;
    int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int32_t err = dx - dy, x = x0, y = y0;
    int dashed = p->style >= 1 && p->style <= 4 && p->width <= 1, alt = p->style == 8;
    while (x != x1 || y != y1) {
        int on = 1;
        if (dashed) {
            const uint8_t *q = pat[p->style];
            int len = 0, k;
            for (k = 0; k < 6 && q[k]; k++)
                len += q[k];
            int ph = *phase % len, acc = 0;
            for (k = 0; k < 6 && q[k]; k++) {
                acc += q[k];
                if (ph < acc)
                    break;
            }
            on = (k & 1) == 0;
        } else if (alt)
            on = (*phase & 1) == 0;
        ++*phase;
        if (on) {
            if (p->width <= 1)
                plot(v, x, y, p->color, p->rop2);
            else
                for (int32_t yy = y - p->width / 2; yy < y - p->width / 2 + p->width; yy++)
                    for (int32_t xx = x - p->width / 2; xx < x - p->width / 2 + p->width; xx++)
                        plot(v, xx, yy, p->color, p->rop2);
        }
        int32_t e2 = 2 * err;
        if (e2 > -dy)
            err -= dy, x += sx;
        if (e2 < dx)
            err += dx, y += sy;
    }
}

/* NtGdiLineTo(hdc, x, y): from the current position, which becomes x y */
void nt_gdi_line_to(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    struct pen p;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    if (!a || dc_tools(dc, &p, &br, &di)) {
        done_value(c, 0);
        return;
    }
    int32_t *cur = (int32_t *)(a + W32K_DC_ATTR_ptlCurrent), x = (int32_t)arg(c, 1), y = (int32_t)arg(c, 2);
    struct gpath *gp = path_open(dc);
    if (gp) {                           /* (recorded, not drawn) */
        path_from(gp, cur);
        path_add(gp, x, y, PT_LINETO);
    } else if (!canvas_of(dc, &v, &di)) {
        int phase = 0;
        line(&v, cur[0], cur[1], x, y, &p, &phase);
        canvas_done(&v);
    }
    cur[0] = x, cur[1] = y;
    done_value(c, 1);
}

/* a rounded rectangle's corner test: (x, y) not beyond the w x h ellipse quarter of the corner it is in */
static int rr_corner(int32_t x, int32_t y, int32_t l, int32_t t, int32_t r, int32_t b, double ax, double ay)
{
    double cx = x < l + ax ? l + ax - 0.5 : x >= r - ax ? r - ax - 0.5 : x;
    double cy = y < t + ay ? t + ay - 0.5 : y >= b - ay ? b - ay - 0.5 : y;
    double dx = (x - cx) / ax, dy = (y - cy) / ay;
    return dx * dx + dy * dy <= 1.0;
}

/* NtGdiRectangle(hdc, l, t, r, b): the brush inside, the pen's outline on its edge (r and b not included) */
void nt_gdi_rectangle(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct pen p;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    if (!dc || dc_tools(dc, &p, &br, &di) || canvas_of(dc, &v, &di)) {
        done_value(c, 0);
        return;
    }
    int32_t l = (int32_t)arg(c, 1), t = (int32_t)arg(c, 2), r = (int32_t)arg(c, 3), b = (int32_t)arg(c, 4);
    if (l > r) { int32_t k = l; l = r; r = k; }
    if (t > b) { int32_t k = t; t = b; b = k; }
    struct gpath *gp = path_open(dc);
    if (gp) {                           /* (recorded: its corners, r and b included, as Windows' path) */
        int32_t q[8] = { l, t, r, t, r, b, l, b };
        path_polygon(gp, q, 4);
        canvas_done(&v);
        done_value(c, 1);
        return;
    }
    int pen = p.color != ~0u;
    if (!pen)
        r--, b--;                       /* (a null pen: one smaller, as Windows) */
    if (br != ~0u)
        for (int32_t y = t + pen; y < b - pen; y++)
            hspan(&v, l + pen, r - pen, y, br, p.rop2);
    if (pen && r > l && b > t) {
        int phase = 0;
        line(&v, l, t, r - 1, t, &p, &phase);
        line(&v, r - 1, t, r - 1, b - 1, &p, &phase);
        line(&v, r - 1, b - 1, l, b - 1, &p, &phase);
        line(&v, l, b - 1, l, t, &p, &phase);
    }
    canvas_done(&v);
    done_value(c, 1);
}

/* NtGdiEllipse(hdc, l, t, r, b): in that rectangle, the brush inside, the pen's outline */
void nt_gdi_ellipse(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct pen p;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    if (!dc || dc_tools(dc, &p, &br, &di) || canvas_of(dc, &v, &di)) {
        done_value(c, 0);
        return;
    }
    int32_t l = (int32_t)arg(c, 1), t = (int32_t)arg(c, 2), r = (int32_t)arg(c, 3), b = (int32_t)arg(c, 4);
    if (l > r) { int32_t k = l; l = r; r = k; }
    if (t > b) { int32_t k = t; t = b; b = k; }
    double cx = (l + r - 1) / 2.0, cy = (t + b - 1) / 2.0, ax = (r - l) / 2.0, ay = (b - t) / 2.0;
    if (ax < 0.5 || ay < 0.5) {
        canvas_done(&v);
        done_value(c, 1);
        return;
    }
#define IN(x, y) ((((x) - cx) / ax) * (((x) - cx) / ax) + (((y) - cy) / ay) * (((y) - cy) / ay) <= 1.0)
    for (int32_t y = t; y < b; y++)
        for (int32_t x = l; x < r; x++) {
            if (!IN(x, y))
                continue;
            int edge = !IN(x - 1, y) || !IN(x + 1, y) || !IN(x, y - 1) || !IN(x, y + 1);
            if (edge && p.color != ~0u)
                plot(&v, x, y, p.color, p.rop2);
            else if (br != ~0u)
                plot(&v, x, y, br, p.rop2);
        }
#undef IN
    canvas_done(&v);
    done_value(c, 1);
}

/* NtGdiMaskBlt(hdcDst, x, y, cx, cy, hdcSrc, xs, ys, hbmMask, xm, ym, rop, crBack): MAKEROP4(fore, back): the
   foreground's ROP where the mask is 1, the background's where 0. No mask, or both the same: a BitBlt. A
   background that keeps the destination (DSTCOPY, wxWidgets' masked bitmaps): the foreground blitted, then the
   destination put back where the mask is 0. Other backgrounds: the foreground's alone (said once) */
void nt_gdi_mask_blt(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC), *sdc = arg(c, 5) ? gobj_get(arg(c, 5), LO_DC) : 0;
    struct gobj *mk = arg(c, 8) ? gobj_get(arg(c, 8), LO_BITMAP) : 0;
    struct img g;
    struct dcinfo si, di;
    int32_t ox = 0, oy = 0, x = (int32_t)arg(c, 1), y = (int32_t)arg(c, 2), w = (int32_t)arg(c, 3), h = (int32_t)arg(c, 4);
    int32_t xm = (int32_t)arg(c, 9), ym = (int32_t)arg(c, 10);
    uint32_t rop = (uint32_t)arg(c, 11), fore = rop & 0xFFFFFF, back = rop >> 24;
    int have = sdc && !dc_source(sdc, &g, &ox, &oy, &si);
    if (!dc || w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        done_value(c, 0);
        return;
    }
    int masked = mk && mk->bm && back != ((fore >> 16) & 0xFF);
    if (masked && back != 0xAA) {
        static int said;
        if (!said++)
            fprintf(stderr, "not: NtGdiMaskBlt: background ROP %#x: the foreground's used\n", back);
        masked = 0;
    }
    uint32_t *keep = 0;
    struct canvas v;
    if (masked && !dc_info(dc, &di) && !canvas_of(dc, &v, &di)) {   /* (the destination as it was) */
        keep = malloc((size_t)w * (size_t)h * 4);
        for (int32_t j = 0; keep && j < h; j++)
            for (int32_t i = 0; i < w; i++) {
                int32_t sx = x + i + v.ox, sy = y + j + v.oy;
                keep[(size_t)j * w + i] = sx >= 0 && sy >= 0 && sx < (int32_t)v.t.s->width && sy < (int32_t)v.t.s->height
                    ? v.t.s->px[(size_t)sy * v.t.s->width + sx] : 0;
            }
        canvas_done(&v);
    }
    int ok = blit(dc, x, y, w, h, have ? &g : 0, ox + (int32_t)arg(c, 6), oy + (int32_t)arg(c, 7), w, h, fore,
                  have ? &si : 0);
    if (keep && !dc_info(dc, &di) && !canvas_of(dc, &v, &di)) {     /* (put back where the mask is 0) */
        const struct surf *ms = mk->bm;
        for (int32_t j = 0; j < h; j++)
            for (int32_t i = 0; i < w; i++) {
                int32_t mx = xm + i, my = ym + j;
                int on = mx >= 0 && my >= 0 && mx < (int32_t)ms->width && my < (int32_t)ms->height &&
                         (ms->px[(size_t)my * ms->width + mx] & 0xFFFFFF);
                if (on)
                    continue;
                int32_t sx = x + i + v.ox, sy = y + j + v.oy;
                if (sx >= v.t.clip[0] && sy >= v.t.clip[1] && sx < v.t.clip[2] && sy < v.t.clip[3])
                    v.t.s->px[(size_t)sy * v.t.s->width + sx] = keep[(size_t)j * w + i];
            }
        canvas_done(&v);
    }
    free(keep);
    done_value(c, ok);
}

/* NtGdiRoundRect(hdc, l, t, r, b, w, h): a rectangle whose corners are quarters of a w x h ellipse: the brush
   inside, the pen's outline (wxWidgets' rounded buttons and panels) */
void nt_gdi_round_rect(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    struct pen p;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    if (!dc || dc_tools(dc, &p, &br, &di) || canvas_of(dc, &v, &di)) {
        done_value(c, 0);
        return;
    }
    int32_t l = (int32_t)arg(c, 1), t = (int32_t)arg(c, 2), r = (int32_t)arg(c, 3), b = (int32_t)arg(c, 4);
    int32_t ew = (int32_t)arg(c, 5), eh = (int32_t)arg(c, 6);
    if (l > r) { int32_t k = l; l = r; r = k; }
    if (t > b) { int32_t k = t; t = b; b = k; }
    if (ew < 0) ew = -ew;
    if (eh < 0) eh = -eh;
    if (ew > r - l) ew = r - l;
    if (eh > b - t) eh = b - t;
    double ax = ew / 2.0, ay = eh / 2.0;
    /* (inside: the rectangle, less what lies beyond each corner's ellipse quarter) */
#define RIN(x, y) ((x) >= l && (x) < r && (y) >= t && (y) < b && \
                   (ax < 0.5 || ay < 0.5 || rr_corner((x), (y), l, t, r, b, ax, ay)))
    for (int32_t y = t; y < b; y++)
        for (int32_t x = l; x < r; x++) {
            if (!RIN(x, y))
                continue;
            int edge = !RIN(x - 1, y) || !RIN(x + 1, y) || !RIN(x, y - 1) || !RIN(x, y + 1);
            if (edge && p.color != ~0u)
                plot(&v, x, y, p.color, p.rop2);
            else if (br != ~0u)
                plot(&v, x, y, br, p.rop2);
        }
#undef RIN
    canvas_done(&v);
    done_value(c, 1);
}

/* NtGdiGradientFill(hdc, TRIVERTEX *, n, mesh, n mesh, mode): mode 0 (GRADIENT_FILL_RECT_H) and 1 (_V): each
   GRADIENT_RECT { upper left, lower right } from one vertex's colour to the other's; 2 (_TRIANGLE): each
   GRADIENT_TRIANGLE's colours mixed by where a pixel lies in it. TRIVERTEX: x, y, then 16-bit red, green, blue,
   alpha (the high byte the colour's) */
void nt_gdi_gradient_fill(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint32_t nv = (uint32_t)arg(c, 2), nm = (uint32_t)arg(c, 4), mode = (uint32_t)arg(c, 5);
    struct pen p;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    if (!dc || !nv || nv > 65536 || !nm || nm > 65536 || mode > 2 || dc_tools(dc, &p, &br, &di)) {
        done_value(c, 0);
        return;
    }
    size_t per = mode == 2 ? 12 : 8;
    uint8_t *vx = malloc((size_t)nv * 16), *ms = malloc((size_t)nm * per);
    if (!vx || !ms || peek(c->q.pid, arg(c, 1), vx, (size_t)nv * 16) || peek(c->q.pid, arg(c, 3), ms, (size_t)nm * per) ||
        canvas_of(dc, &v, &di)) {
        free(vx), free(ms);
        done_value(c, 0);
        return;
    }
#define VX(i) (*(int32_t *)(vx + 16 * (size_t)(i)))
#define VY(i) (*(int32_t *)(vx + 16 * (size_t)(i) + 4))
#define VC(i, k) ((double)(*(uint16_t *)(vx + 16 * (size_t)(i) + 8 + 2 * (k)) >> 8))
#define MIX(cr, cg, cb) (di.mono ? mono_of(((uint32_t)(cr) << 16) | ((uint32_t)(cg) << 8) | (uint32_t)(cb), 0xFFFFFF) : \
                         ((uint32_t)(cr) << 16) | ((uint32_t)(cg) << 8) | (uint32_t)(cb))
    int ok = 1;
    for (uint32_t m = 0; m < nm && ok; m++) {
        uint32_t *ix = (uint32_t *)(ms + per * m);
        if (ix[0] >= nv || ix[1] >= nv || (mode == 2 && ix[2] >= nv)) {
            ok = 0;
            break;
        }
        if (mode < 2) {
            uint32_t a = ix[0], z = ix[1];
            int32_t l = VX(a), t = VY(a), r = VX(z), b = VY(z);
            if (mode == 0 ? l > r : t > b) {    /* (the colours run along the gradient's own axis) */
                uint32_t q = a; a = z; z = q;
            }
            if (l > r) { int32_t k = l; l = r; r = k; }
            if (t > b) { int32_t k = t; t = b; b = k; }
            for (int32_t y = t; y < b; y++)
                for (int32_t x = l; x < r; x++) {
                    double f = mode == 0 ? (r - l > 1 ? (double)(x - l) / (r - l - 1) : 0)
                                         : (b - t > 1 ? (double)(y - t) / (b - t - 1) : 0);
                    plot(&v, x, y, MIX(VC(a, 0) + (VC(z, 0) - VC(a, 0)) * f + 0.5, VC(a, 1) + (VC(z, 1) - VC(a, 1)) * f + 0.5,
                                       VC(a, 2) + (VC(z, 2) - VC(a, 2)) * f + 0.5), 13);
                }
        } else {
            uint32_t i0 = ix[0], i1 = ix[1], i2 = ix[2];
            double x0 = VX(i0), y0 = VY(i0), x1 = VX(i1), y1 = VY(i1), x2 = VX(i2), y2 = VY(i2);
            double den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
            if (den == 0)
                continue;
            int32_t xl = (int32_t)fmin(x0, fmin(x1, x2)), xr = (int32_t)fmax(x0, fmax(x1, x2));
            int32_t yt = (int32_t)fmin(y0, fmin(y1, y2)), yb = (int32_t)fmax(y0, fmax(y1, y2));
            for (int32_t y = yt; y < yb; y++)
                for (int32_t x = xl; x < xr; x++) {
                    double px = x + 0.5, py = y + 0.5;
                    double w0 = ((y1 - y2) * (px - x2) + (x2 - x1) * (py - y2)) / den;
                    double w1 = ((y2 - y0) * (px - x2) + (x0 - x2) * (py - y2)) / den, w2 = 1 - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0)
                        continue;
                    plot(&v, x, y, MIX(VC(i0, 0) * w0 + VC(i1, 0) * w1 + VC(i2, 0) * w2 + 0.5,
                                       VC(i0, 1) * w0 + VC(i1, 1) * w1 + VC(i2, 1) * w2 + 0.5,
                                       VC(i0, 2) * w0 + VC(i1, 2) * w1 + VC(i2, 2) * w2 + 0.5), 13);
                }
        }
    }
#undef VX
#undef VY
#undef VC
#undef MIX
    canvas_done(&v);
    free(vx), free(ms);
    done_value(c, ok);
}

/* polygons' inside (nc of them, counts[i] points each, one after another in pt), the brush, by the fill mode (1
   ALTERNATE, 2 WINDING) over them all */
static void poly_fill_n(struct canvas *v, const int32_t *pt, const uint32_t *counts, uint32_t nc, uint32_t color, int r2,
                        int winding)
{
    uint32_t n = 0;
    for (uint32_t j = 0; j < nc; j++)
        n += counts[j];
    if (n < 3 || color == ~0u)
        return;
    int32_t ymin = INT32_MAX, ymax = INT32_MIN;
    for (uint32_t i = 0; i < n; i++) {
        if (pt[2 * i + 1] < ymin) ymin = pt[2 * i + 1];
        if (pt[2 * i + 1] > ymax) ymax = pt[2 * i + 1];
    }
    double *xs = malloc(sizeof *xs * n);
    int *dir = malloc(sizeof *dir * n);
    for (int32_t y = ymin; xs && dir && y < ymax; y++) {
        double sy = y + 0.5;
        uint32_t k = 0, at = 0;
        for (uint32_t j = 0; j < nc; at += counts[j++])
            for (uint32_t i = 0, m = counts[j]; m >= 2 && i < m; i++) {     /* (each polygon's edges, closed) */
                const int32_t *a = pt + 2 * (at + i), *b = pt + 2 * (at + (i + 1) % m);
                double x0 = a[0], y0 = a[1], x1 = b[0], y1 = b[1];
                if ((y0 <= sy && y1 > sy) || (y1 <= sy && y0 > sy)) {
                    xs[k] = x0 + (sy - y0) * (x1 - x0) / (y1 - y0);
                    dir[k++] = y1 > y0 ? 1 : -1;
                }
            }
        for (uint32_t i = 1; i < k; i++)    /* (a few: insertion) */
            for (uint32_t j = i; j > 0 && xs[j - 1] > xs[j]; j--) {
                double t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t;
                int d = dir[j]; dir[j] = dir[j - 1]; dir[j - 1] = d;
            }
        int wind = 0;
        for (uint32_t i = 0; i + 1 < k; i++) {
            wind += dir[i];
            int in = winding ? wind != 0 : (i & 1) == 0;
            if (in)
                hspan(v, (int32_t)(xs[i] + 0.5), (int32_t)(xs[i + 1] + 0.5), y, color, r2);
        }
    }
    free(xs);
    free(dir);
}

static void poly_fill(struct canvas *v, const int32_t *pt, uint32_t n, uint32_t color, int r2, int winding)
{
    poly_fill_n(v, pt, &n, 1, color, r2, winding);
}

/* NtGdiPolyPolyDraw(hdc, points, counts, ncounts, type): polygons (1), polylines (2), PolylineTo (4), a region (6) */
static void poly_rgn(struct call *c)
{
    uint32_t nc = (uint32_t)arg(c, 3), counts[256], total = 0;
    if (!nc || nc > 256 || peek(c->q.pid, arg(c, 2), counts, nc * 4)) {
        done_value(c, 0);
        return;
    }
    for (uint32_t i = 0; i < nc; i++)
        total += counts[i] < 65536 ? counts[i] : 65536;
    int32_t *pt = total && total <= 65536 ? malloc(8 * (size_t)total) : 0;
    if (!pt || peek(c->q.pid, arg(c, 1), pt, 8 * (size_t)total)) {
        free(pt);
        done_value(c, 0);
        return;
    }
    region_new_done(c, rs_polygons(pt, counts, nc, (uint32_t)arg(c, 0) == 2 /* WINDING */));
    free(pt);
}

void nt_gdi_poly_poly_draw(struct call *c)
{
    if ((uint32_t)arg(c, 4) == 6) {     /* GdiPolyPolyRgn: CreatePolyPolygonRgn (hdc: the fill mode) */
        poly_rgn(c);
        return;
    }
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    uint32_t nc = (uint32_t)arg(c, 3), type = (uint32_t)arg(c, 4), counts[256], total = 0;
    struct pen p;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    if (!a || !nc || nc > 256 || peek(c->q.pid, arg(c, 2), counts, nc * 4) || dc_tools(dc, &p, &br, &di) ||
        (type != 1 && type != 2 && type != 4)) {
        done_value(c, 0);
        return;
    }
    for (uint32_t i = 0; i < nc; i++)
        total += counts[i] < 65536 ? counts[i] : 65536;
    int32_t *pt = total && total <= 65536 ? malloc(8 * (size_t)total) : 0;
    if (!pt || peek(c->q.pid, arg(c, 1), pt, 8 * (size_t)total) || canvas_of(dc, &v, &di)) {
        free(pt);
        done_value(c, 0);
        return;
    }
    int32_t *cur = (int32_t *)(a + W32K_DC_ATTR_ptlCurrent);
    uint32_t at = 0;
    struct gpath *gp = path_open(dc);
    for (uint32_t k = 0; k < nc; k++) {
        const int32_t *q = pt + 2 * at;
        uint32_t n = counts[k];
        int phase = 0;
        if (gp) {                       /* (recorded, not drawn) */
            if (type == 1)
                path_polygon(gp, q, n);
            else if (type == 2)
                for (uint32_t i = 0; i < n; i++)
                    path_add(gp, q[2 * i], q[2 * i + 1], i ? PT_LINETO : PT_MOVETO);
            else {
                path_from(gp, cur);
                for (uint32_t i = 0; i < n; i++)
                    path_add(gp, q[2 * i], q[2 * i + 1], PT_LINETO);
                if (n)
                    cur[0] = q[2 * n - 2], cur[1] = q[2 * n - 1];
            }
        } else if (type == 1) {
            poly_fill(&v, q, n, br, p.rop2, *(uint32_t *)(a + W32K_DC_ATTR_lFillMode) == 2 /* WINDING: gdi32 sets lFillMode */);
            for (uint32_t i = 0; i < n && n > 1; i++)
                line(&v, q[2 * i], q[2 * i + 1], q[2 * ((i + 1) % n)], q[2 * ((i + 1) % n) + 1], &p, &phase);
        } else if (type == 2) {
            for (uint32_t i = 0; i + 1 < n; i++)
                line(&v, q[2 * i], q[2 * i + 1], q[2 * i + 2], q[2 * i + 3], &p, &phase);
        } else {
            for (uint32_t i = 0; i < n; i++) {
                line(&v, cur[0], cur[1], q[2 * i], q[2 * i + 1], &p, &phase);
                cur[0] = q[2 * i], cur[1] = q[2 * i + 1];
            }
        }
        at += n;
    }
    canvas_done(&v);
    free(pt);
    done_value(c, 1);
}

/* ---- paths used ---- */

/* a path flattened: its figures as polygons (Beziers as 16 lines each), one after another; closed[i]: the figure
   closed (CloseFigure, a polygon) */
struct flat { int32_t *pt; uint32_t *counts; uint8_t *closed; uint32_t n, nc; };

static void flat_free(struct flat *f)
{
    free(f->pt);
    free(f->counts);
    free(f->closed);
    memset(f, 0, sizeof *f);
}

static int flat_add(struct flat *f, uint32_t *cap, int32_t x, int32_t y)
{
    if (f->n == *cap) {
        int32_t *q = realloc(f->pt, 16 * (size_t)*cap + 64);
        if (!q)
            return -1;
        f->pt = q, *cap = *cap * 2 + 8;
    }
    f->pt[2 * f->n] = x, f->pt[2 * f->n + 1] = y, f->n++;
    f->counts[f->nc - 1]++;
    return 0;
}

static int path_flatten(const struct gpath *p, struct flat *f)
{
    uint32_t cap = 0, figs = 0;
    memset(f, 0, sizeof *f);
    for (uint32_t i = 0; i < p->n; i++)
        figs += p->ty[i] == PT_MOVETO || i == 0;
    f->counts = calloc(figs + 1, sizeof *f->counts);
    f->closed = calloc(figs + 1, 1);
    if (!f->counts || !f->closed)
        return flat_free(f), -1;
    for (uint32_t i = 0; i < p->n; i++) {
        uint8_t t = p->ty[i] & ~PT_CLOSEFIGURE;
        if (t == PT_MOVETO || i == 0) {
            f->nc++;
            if (flat_add(f, &cap, p->pt[2 * i], p->pt[2 * i + 1]))
                return flat_free(f), -1;
        } else if (t == PT_BEZIERTO && i + 2 < p->n && f->n) {
            double x0 = f->pt[2 * f->n - 2], y0 = f->pt[2 * f->n - 1];
            const int32_t *q = p->pt + 2 * i;
            for (int k = 1; k <= 16; k++) {
                double u = k / 16.0, w = 1 - u;
                double x = w * w * w * x0 + 3 * w * w * u * q[0] + 3 * w * u * u * q[2] + u * u * u * q[4];
                double y = w * w * w * y0 + 3 * w * w * u * q[1] + 3 * w * u * u * q[3] + u * u * u * q[5];
                if (flat_add(f, &cap, (int32_t)(x < 0 ? x - 0.5 : x + 0.5), (int32_t)(y < 0 ? y - 0.5 : y + 0.5)))
                    return flat_free(f), -1;
            }
            i += 2;
            t = p->ty[i] & ~PT_CLOSEFIGURE;
        } else if (flat_add(f, &cap, p->pt[2 * i], p->pt[2 * i + 1]))
            return flat_free(f), -1;
        if (p->ty[i] & PT_CLOSEFIGURE)
            f->closed[f->nc - 1] = 1;
    }
    return 0;
}

/* the DC's path, closed (EndPath's), flattened; 0 when it has none */
static int path_done(struct gobj *dc, struct flat *f)
{
    return dc && dc->path && !dc->path->open && !path_flatten(dc->path, f) ? 0 : -1;
}

/* fill (the brush, the fill mode), stroke (the pen) the DC's closed path: used up */
static void path_draw(struct call *c, int fill, int stroke)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    struct pen pn;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    struct flat f;
    if (!a || dc_tools(dc, &pn, &br, &di) || path_done(dc, &f)) {
        done_value(c, 0);
        return;
    }
    if (!canvas_of(dc, &v, &di)) {
        if (fill)
            poly_fill_n(&v, f.pt, f.counts, f.nc, br, pn.rop2, *(uint32_t *)(a + W32K_DC_ATTR_lFillMode) == 2 /* WINDING: gdi32 sets lFillMode */);
        if (stroke)
            for (uint32_t k = 0, at = 0; k < f.nc; at += f.counts[k++]) {
                const int32_t *q = f.pt + 2 * at;
                uint32_t m = f.counts[k];
                int phase = 0, closed = f.closed[k] || fill;
                for (uint32_t i = 0; i + 1 < m + (closed && m > 2); i++)
                    line(&v, q[2 * i], q[2 * i + 1], q[2 * ((i + 1) % m)], q[2 * ((i + 1) % m) + 1], &pn, &phase);
            }
        canvas_done(&v);
    }
    flat_free(&f);
    path_free(dc);
    done_value(c, 1);
}

/* NtGdiBeginPath(hdc): a new path (the one before discarded) */
void nt_gdi_begin_path(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    if (!dc) {
        done_value(c, 0);
        return;
    }
    path_free(dc);
    dc->path = calloc(1, sizeof *dc->path);
    if (dc->path)
        dc->path->open = 1;
    done_value(c, dc->path != 0);
}

/* NtGdiEndPath(hdc): the path closed, to be used */
void nt_gdi_end_path(struct call *c)
{
    struct gpath *p = path_open(gobj_get(arg(c, 0), LO_DC));
    if (p)
        p->open = 0;
    done_value(c, p != 0);
}

/* NtGdiAbortPath(hdc) */
void nt_gdi_abort_path(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    path_free(dc);
    done_value(c, dc != 0);
}

/* NtGdiCloseFigure(hdc): the figure being recorded closed */
void nt_gdi_close_figure(struct call *c)
{
    struct gpath *p = path_open(gobj_get(arg(c, 0), LO_DC));
    if (p && p->n)
        p->ty[p->n - 1] |= PT_CLOSEFIGURE;
    done_value(c, p && p->n);
}

void nt_gdi_fill_path(struct call *c) { path_draw(c, 1, 0); }
void nt_gdi_stroke_path(struct call *c) { path_draw(c, 0, 1); }
void nt_gdi_stroke_and_fill_path(struct call *c) { path_draw(c, 1, 1); }

/* the DC's closed path as a region (device coordinates, by its fill mode): used up; 0 when none */
static struct rset *path_region(struct gobj *dc)
{
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    struct flat f;
    if (!a || path_done(dc, &f))
        return 0;
    int32_t dx, dy;
    dc_org(dc, &dx, &dy);
    for (uint32_t i = 0; i < f.n; i++)
        f.pt[2 * i] += dx, f.pt[2 * i + 1] += dy;
    struct rset *rs = rs_polygons(f.pt, f.counts, f.nc, *(uint32_t *)(a + W32K_DC_ATTR_lFillMode) == 2 /* WINDING: gdi32 sets lFillMode */);
    flat_free(&f);
    path_free(dc);
    return rs;
}

/* NtGdiPathToRegion(hdc): a region of the path */
void nt_gdi_path_to_region(struct call *c)
{
    struct rset *rs = path_region(gobj_get(arg(c, 0), LO_DC));
    if (!rs) {
        done_value(c, 0);
        return;
    }
    region_new_done(c, rs);
}

/* NtGdiSelectClipPath(hdc, mode): the clip combined with the path's region (RGN_AND..RGN_COPY) */
void nt_gdi_select_clip_path(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint32_t mode = (uint32_t)arg(c, 1);
    struct rset *r = dc && mode >= 1 && mode <= 5 ? path_region(dc) : 0;
    if (!r) {
        done_value(c, 0);
        return;
    }
    struct rset *cur = mode != 5 ? clip_get(dc) : 0;
    struct rset *n = mode == 5 || cur ? rs_combine(mode == 5 ? r : cur, mode == 5 ? 0 : r, (int)mode) : 0;
    rs_free(r);
    rs_free(cur);
    if (n)
        clip_set_rs(dc, n);
    done_value(c, n != 0);
}

/* NtGdiPolyDraw(hdc, points, types, count): PT_MOVETO, PT_LINETO, PT_BEZIERTO (3 points), each maybe
   PT_CLOSEFIGURE: recorded in a path, else drawn with the pen; the current position follows */
void nt_gdi_poly_draw(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    uint32_t n = (uint32_t)arg(c, 3);
    int32_t *pt = n && n <= 65536 ? malloc(8 * (size_t)n) : 0;
    uint8_t *ty = pt ? malloc(n) : 0;
    if (!a || !ty || peek(c->q.pid, arg(c, 1), pt, 8 * (size_t)n) || peek(c->q.pid, arg(c, 2), ty, n)) {
        free(pt);
        free(ty);
        done_value(c, 0);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {     /* (well formed: Beziers in threes; else nothing, as Windows) */
        uint8_t t = ty[i] & ~PT_CLOSEFIGURE;
        if (t == PT_BEZIERTO) {
            if (i + 2 >= n || (ty[i + 1] & ~PT_CLOSEFIGURE) != PT_BEZIERTO || (ty[i + 2] & ~PT_CLOSEFIGURE) != PT_BEZIERTO)
                t = 0;
            i += 2;
        }
        if (t != PT_MOVETO && t != PT_LINETO && t != PT_BEZIERTO) {
            free(pt);
            free(ty);
            done_value(c, 0);
            return;
        }
    }
    int32_t *cur = (int32_t *)(a + W32K_DC_ATTR_ptlCurrent);
    struct gpath *gp = path_open(dc), tmp = { 0, 0, 0, 0, 0 };
    struct gpath *p = gp ? gp : &tmp;  /* (drawn: through a path of its own, flattened) */
    int32_t start[2] = { cur[0], cur[1] };
    if (ty[0] != PT_MOVETO)
        path_from(p, cur);
    for (uint32_t i = 0; i < n; i++) {
        path_add(p, pt[2 * i], pt[2 * i + 1], ty[i]);
        if ((ty[i] & ~PT_CLOSEFIGURE) == PT_MOVETO)
            start[0] = pt[2 * i], start[1] = pt[2 * i + 1];
        if (ty[i] & PT_CLOSEFIGURE)        /* (closed: the position back at the figure's start) */
            cur[0] = start[0], cur[1] = start[1];
        else
            cur[0] = pt[2 * i], cur[1] = pt[2 * i + 1];
    }
    if (!gp) {
        struct pen pn;
        uint32_t br;
        struct dcinfo di;
        struct canvas v;
        struct flat f;
        if (!dc_tools(dc, &pn, &br, &di) && !path_flatten(p, &f)) {
            if (!canvas_of(dc, &v, &di)) {
                for (uint32_t k = 0, at = 0; k < f.nc; at += f.counts[k++]) {
                    const int32_t *q = f.pt + 2 * at;
                    uint32_t m = f.counts[k];
                    int phase = 0;
                    for (uint32_t i = 0; i + 1 < m + (f.closed[k] && m > 2); i++)
                        line(&v, q[2 * i], q[2 * i + 1], q[2 * ((i + 1) % m)], q[2 * ((i + 1) % m) + 1], &pn, &phase);
                }
                canvas_done(&v);
            }
            flat_free(&f);
        }
        free(tmp.pt);
        free(tmp.ty);
    }
    free(pt);
    free(ty);
    done_value(c, 1);
}

/* a window's client rectangle (l t r b, client coordinates) inverted, where it shows: the caret */
/* r of window w XORed with mask (r's size, 0x00RRGGBB, top row first): a caret's; mask 0: inverted */
void gdi_xor(uint32_t w, const int32_t *r, const uint32_t *mask)
{
    uint32_t top = top_of(w);
    struct surf *s = surf_of(top, 1);
    if (!s)
        return;
    int32_t *tr = rc(top, 0), *cr = rc(w, 1), ox = cr[0] - tr[0], oy = cr[1] - tr[1];
    int32_t x0 = ox + r[0], y0 = oy + r[1], x1 = ox + r[2], y1 = oy + r[3], mw = r[2] - r[0];
    int32_t bx = x0, by = y0;           /* (the mask's origin) */
    if (x0 < ox) x0 = ox;
    if (y0 < oy) y0 = oy;
    if (x1 > ox + cr[2] - cr[0]) x1 = ox + cr[2] - cr[0];
    if (y1 > oy + cr[3] - cr[1]) y1 = oy + cr[3] - cr[1];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)s->width) x1 = (int32_t)s->width;
    if (y1 > (int32_t)s->height) y1 = (int32_t)s->height;
    if (x0 >= x1 || y0 >= y1)
        return;
    int any = 0;
    for (int32_t y = y0; y < y1; y++)
        for (int32_t x = x0; x < x1; x++) {
            uint32_t m = mask ? mask[(size_t)(y - by) * (size_t)mw + (size_t)(x - bx)] & 0xFFFFFF : 0xFFFFFF;
            s->px[(size_t)y * s->width + (size_t)x] ^= m;
            any |= m != 0;
        }
    if (any) {
        int32_t d[4] = { x0, y0, x1, y1 };
        display_damage(top, d);
    }
}

void gdi_invert(uint32_t w, const int32_t *r)
{
    if (verbose > 1)
        fprintf(stderr, "not:   gdi_invert w %#x %d,%d-%d,%d %d %d\n", w, r[0], r[1], r[2], r[3], 0, 0);
    uint32_t top = top_of(w);
    struct surf *s = surf_of(top, 1);
    if (!s)
        return;
    int32_t *tr = rc(top, 0), *cr = rc(w, 1), ox = cr[0] - tr[0], oy = cr[1] - tr[1];
    int32_t x0 = ox + r[0], y0 = oy + r[1], x1 = ox + r[2], y1 = oy + r[3];
    if (x0 < ox) x0 = ox;
    if (y0 < oy) y0 = oy;
    if (x1 > ox + cr[2] - cr[0]) x1 = ox + cr[2] - cr[0];
    if (y1 > oy + cr[3] - cr[1]) y1 = oy + cr[3] - cr[1];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)s->width) x1 = (int32_t)s->width;
    if (y1 > (int32_t)s->height) y1 = (int32_t)s->height;
    if (x0 >= x1 || y0 >= y1)
        return;
    for (int32_t y = y0; y < y1; y++)
        for (int32_t x = x0; x < x1; x++)
            s->px[(size_t)y * s->width + (size_t)x] ^= 0xFFFFFF;
    int32_t d[4] = { x0, y0, x1, y1 };
    display_damage(top, d);
}

/* NtGdiCreatePatternBrushInternal(bitmap, pen, 8x8): its 8x8 pixels, which PatBlt repeats (a monochrome one's
   in the DC's text and background colours); elsewhere (shapes' insides) the bitmap's average colour */
void nt_gdi_create_pattern_brush_internal(struct call *c)
{
    struct gobj *bm = gobj_get(arg(c, 0), LO_BITMAP);
    uint32_t col = 0x808080;
    if (bm && bm->bm && bm->bm->width && bm->bm->height) {
        uint64_t sum[3] = { 0, 0, 0 }, n = 0;
        for (uint32_t y = 0; y < bm->bm->height && y < 8; y++)
            for (uint32_t x = 0; x < bm->bm->width && x < 8; x++, n++)
                for (int k = 0; k < 3; k++)
                    sum[k] += bm->bm->px[(size_t)y * bm->bm->width + x] >> (8 * k) & 0xFF;
        uint32_t px = (uint32_t)(sum[0] / n) | (uint32_t)(sum[1] / n) << 8 | (uint32_t)(sum[2] / n) << 16;
        col = (px & 0xFF) << 16 | (px & 0xFF00) | (px >> 16 & 0xFF);   /* (a pixel 0xRRGGBB: a COLORREF) */
    }
    uint32_t a = attr_alloc(c->q.pid, W32K_BRUSH_ATTR_SIZE);
    uint64_t h = a ? make_brush(c->q.pid, col, 0, LO_BRUSH) : 0;
    if (!h) {
        attr_free(c->q.pid, a);
        done_value(c, 0);
        return;
    }
    gobj_attr(h, gobjs[h & 0xFFFF], a);
    *(uint32_t *)(attr_ptr(c->q.pid, a) + W32K_BRUSH_ATTR_lbColor) = col;
    struct gobj *o = gobjs[h & 0xFFFF];
    if (bm && bm->bm && bm->bm->width && bm->bm->height && (o->pat = malloc(64 * 4))) {
        for (uint32_t y = 0; y < 8; y++)            /* (its top left 8x8, repeated if smaller) */
            for (uint32_t x = 0; x < 8; x++)
                o->pat[y * 8 + x] = bm->bm->px[(size_t)(y % bm->bm->height) * bm->bm->width + x % bm->bm->width] & 0xFFFFFF;
        o->pat_mono = bm->bpp == 1;
    }
    done_value(c, h);
}

/* DefWindowProc's WM_CTLCOLOR* (0x132-0x138): the DC's text and background colours, the brush (edits and list
   boxes: the window's colours; the rest: the button face's) */
uint64_t gdi_ctlcolor_default(uint64_t hdc, uint32_t msg)
{
    uint32_t bg = msg == 0x133 || msg == 0x134 ? 5 /* COLOR_WINDOW */ : 15 /* COLOR_3DFACE */;
    uint32_t fg = A32(OFF_SI + W32K_SERVERINFO_argbSystem + 4 * 8 /* COLOR_WINDOWTEXT */);
    uint32_t bc = A32(OFF_SI + W32K_SERVERINFO_argbSystem + 4 * bg);
    struct gobj *dc = gobj_get(hdc, LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    if (a) {
        *(uint32_t *)(a + W32K_DC_ATTR_crForegroundClr) = *(uint32_t *)(a + W32K_DC_ATTR_ulForegroundClr) = fg;
        *(uint32_t *)(a + W32K_DC_ATTR_crBackgroundClr) = *(uint32_t *)(a + W32K_DC_ATTR_ulBackgroundClr) = bc;
    }
    return A64(OFF_SI + W32K_SERVERINFO_ahbrSystem + 8 * bg);
}

/* ---- palettes: kept and given back; the display is true colour, so nothing is realized into it ---- */

/* NtGdiCreatePaletteInternal(LOGPALETTE *, entries) */
void nt_gdi_create_palette_internal(struct call *c)
{
    uint32_t n = (uint32_t)arg(c, 1);
    uint32_t *pe = n && n <= 65536 ? malloc(4 * (size_t)n) : 0;
    struct gobj *o;
    uint64_t h = 0;
    if (pe && !peek(c->q.pid, arg(c, 0) + 4, pe, 4 * n) && (h = gobj_new(LO_PALETTE, c->q.pid, 0, &o))) {
        o->pe = pe;
        o->npe = (int)n;
        pe = 0;
    }
    free(pe);
    done_value(c, h);
}

static struct gobj *palette_get(uint64_t h)
{
    return h == stock[15] ? gobjs[h & 0xFFFF] : gobj_get(h, LO_PALETTE);
}

/* NtGdiDoPalette(hpal, start, count, PALETTEENTRY *, function, inbound): GdiPalAnimate 0, SetEntries 1,
   GetEntries 2 (no buffer: how many), GetSystemEntries 3 (the default's); colour tables (4, 5) not here: 0 */
void nt_gdi_do_palette(struct call *c)
{
    uint32_t fn = (uint32_t)arg(c, 4), start = (uint32_t)arg(c, 1), n = (uint32_t)arg(c, 2);
    struct gobj *p = palette_get(fn == 3 ? stock[15] : arg(c, 0));
    if (!p || !p->pe || fn > 3) {
        done_value(c, 0);
        return;
    }
    if (fn == 2 && !arg(c, 3)) {
        done_value(c, (uint64_t)p->npe);
        return;
    }
    if (start >= (uint32_t)p->npe) {
        done_value(c, 0);
        return;
    }
    if (n > (uint32_t)p->npe - start)
        n = (uint32_t)p->npe - start;
    int bad = fn <= 1 ? (p->pid ? peek(c->q.pid, arg(c, 3), p->pe + start, 4 * n) : 1)
                      : poke(c->q.pid, arg(c, 3), p->pe + start, 4 * n);
    done_value(c, bad ? 0 : n);
}

/* NtUserSelectPalette(hdc, hpal, force background): the palette before */
uint64_t gdi_select_palette(uint64_t hdc, uint64_t hpal)
{
    struct gobj *dc = gobj_get(hdc, LO_DC);
    if (!dc || !palette_get(hpal))
        return 0;
    uint64_t old = dc->hpal ? dc->hpal : stock[15];
    dc->hpal = hpal == stock[15] ? 0 : hpal;
    return old;
}

void nt_user_select_palette(struct call *c)
{
    done_value(c, gdi_select_palette(arg(c, 0), arg(c, 1)));
}

/* RealizePalette (NtUserCallOneParam): entries mapped into the system palette: none, a true colour display */
uint32_t gdi_realize_palette(uint64_t hdc)
{
    return gobj_get(hdc, LO_DC) ? 0 : 0xFFFFFFFFu;
}

/* a process's GDI objects (GetGuiResources' GR_GDIOBJECTS) */
int gdi_count(int pid)
{
    int n = 0;
    for (uint32_t i = 16; i < NGOBJ; i++)
        n += gobjs[i] && gobjs[i]->pid == pid;
    return n;
}

/* NtGdiGetDCObject(hdc, GDI_OBJECT_TYPE_*): GetCurrentObject's font, bitmap, palette (gdi32 reads the pen and the
   brush from DC_ATTR itself) */
void nt_gdi_get_dc_object(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    uint32_t type = (uint32_t)arg(c, 1);
    uint64_t h = 0;
    if (!a)
        ;
    else if (type == 0x000a0000)        /* GDI_OBJECT_TYPE_FONT */
        h = *(uint64_t *)(a + W32K_DC_ATTR_hlfntNew);
    else if (type == 0x00050000)        /* GDI_OBJECT_TYPE_BITMAP: a memory DC's, else the 1x1 default */
        h = dc->memory && dc->hbm ? dc->hbm : stock[20];
    else if (type == 0x00080000)        /* GDI_OBJECT_TYPE_PALETTE: the one selected, else the default */
        h = dc->hpal ? dc->hpal : stock[15];
    else if (type == 0x00100000)
        h = *(uint64_t *)(a + W32K_DC_ATTR_hbrush);
    else if (type == 0x00300000 || type == 0x00500000)
        h = *(uint64_t *)(a + W32K_DC_ATTR_hpen);
    done_value(c, h);
}

/* NtGdiGetGlyphIndicesW(hdc, WCHAR *, count, WORD *indices, flags): the font's glyph for each (missing: 0, or
   0xFFFF with GGI_MARK_NONEXISTING_GLYPHS); how many */
void nt_gdi_get_glyph_indices_w(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    int32_t n = (int32_t)arg(c, 2);
    uint16_t *s = f && n >= 0 && n <= 0x10000 ? str_arg(c, arg(c, 1), n) : 0;
    uint16_t *out = s ? malloc((size_t)(n ? n : 1) * 2) : 0;
    if (!out || !arg(c, 3)) {
        free(s);
        free(out);
        done_value(c, 0xFFFFFFFFu);     /* GDI_ERROR */
        return;
    }
    for (int32_t i = 0; i < n; i++) {
        int gi = font_glyph_index(f, s[i]);
        out[i] = gi ? (uint16_t)gi : (arg(c, 4) & 1) ? 0xFFFF : 0;
    }
    int bad = n && poke(c->q.pid, arg(c, 3), out, (size_t)n * 2);
    free(s);
    free(out);
    done_value(c, bad ? 0xFFFFFFFFu : (uint64_t)n);
}

/* NtGdiGetGlyphOutline(hdc, wch, format, GLYPHMETRICS *, size, buffer, MAT2 *, ignore rotation): a glyph's box and
   its coverage, as the DC's font draws it: GGO_METRICS, GGO_BITMAP (1 bit, rows to 4 bytes), GGO_GRAY2/4/8_BITMAP
   (a byte a pixel, 0..4/16/64, rows to 4 bytes); GGO_GLYPH_INDEX: wch is one. No buffer: the size it takes. The
   outlines (GGO_NATIVE, GGO_BEZIER): GDI_ERROR, not here yet; the matrix: not applied (gdiplus passes identity) */
void nt_gdi_get_glyph_outline(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    uint32_t fmt = (uint32_t)arg(c, 2), ch = (uint16_t)arg(c, 1);
    uint32_t kind = fmt & ~0x180u, size = (uint32_t)arg(c, 4);   /* (GGO_GLYPH_INDEX, GGO_UNHINTED off) */
    uint64_t buf = arg(c, 5);
    if (!f || (kind != 0 && kind != 1 && (kind < 4 || kind > 6))) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    if (fmt & 0x80)
        ch = FONT_GLYPH_INDEX | ch;
    int w = 0, h = 0, x = 0, y = 0;
    const uint8_t *g = font_glyph(f, ch, &w, &h, &x, &y);
    if (!g)
        w = h = 0;
    uint8_t gm[20];                     /* GLYPHMETRICS: black box, origin (x, up from the baseline), cell advance */
    int32_t v[4] = { w ? w : 1, h ? h : 1, w ? x : 0, h ? -y : 0 };
    int16_t inc[2] = { (int16_t)font_advance(f, ch), 0 };
    memcpy(gm, v, 16);
    memcpy(gm + 16, inc, 4);
    if (arg(c, 3) && poke(c->q.pid, arg(c, 3), gm, 20)) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    if (kind == 0) {                    /* (GGO_METRICS: done) */
        done_value(c, 1);
        return;
    }
    uint32_t pitch = kind == 1 ? (((uint32_t)w + 31) / 32) * 4 : ((uint32_t)w + 3) & ~3u, need = pitch * (uint32_t)h;
    if (!buf || !size) {
        done_value(c, need);
        return;
    }
    if (size < need) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    uint8_t *o = need ? calloc(need, 1) : 0;
    if (need && !o) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    int top = kind == 4 ? 4 : kind == 5 ? 16 : 64;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint8_t p = g[j * w + i];
            if (kind == 1) {
                if (p >= 128)
                    o[j * pitch + (uint32_t)i / 8] |= (uint8_t)(0x80 >> (i & 7));
            } else
                o[j * pitch + (uint32_t)i] = (uint8_t)((p * top + 127) / 255);
        }
    int bad = need && poke(c->q.pid, buf, o, need);
    free(o);
    done_value(c, bad ? 0xFFFFFFFFu : need);
}

/* NtGdiGetFontData(hdc, table, offset, buffer, size): the font file's bytes (no buffer: how many) */
void nt_gdi_get_font_data(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    struct font *f = a ? font_of(*(uint64_t *)(a + W32K_DC_ATTR_hlfntNew)) : 0;
    uint32_t n = (uint32_t)arg(c, 4);
    if (!f) {
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    if (!arg(c, 3) || !n) {
        long size = font_data(f, (uint32_t)arg(c, 1), (uint32_t)arg(c, 2), 0, 0);
        done_value(c, size < 0 ? 0xFFFFFFFFu : (uint64_t)size);
        return;
    }
    uint8_t *b = n <= (64u << 20) ? malloc(n) : 0;
    long got = b ? font_data(f, (uint32_t)arg(c, 1), (uint32_t)arg(c, 2), b, n) : -1;
    if (got < 0 || (got && poke(c->q.pid, arg(c, 3), b, (size_t)got))) {
        free(b);
        done_value(c, 0xFFFFFFFFu);
        return;
    }
    free(b);
    done_value(c, (uint64_t)got);
}

/* NtGdiRectVisible(hdc, RECT *): is any of it (logical coordinates) inside what the DC draws on */
void nt_gdi_rect_visible(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    int32_t r[4];
    struct target t;
    if (!a || peek(c->q.pid, arg(c, 1), r, 16) || target_of(dc, &t)) {
        done_value(c, 0);
        return;
    }
    int32_t *vo = (int32_t *)(a + W32K_DC_ATTR_ptlViewportOrg), *wo = (int32_t *)(a + W32K_DC_ATTR_ptlWindowOrg);
    int32_t dx = t.ox + vo[0] - wo[0], dy = t.oy + vo[1] - wo[1];
    int32_t x0 = (r[0] < r[2] ? r[0] : r[2]) + dx, x1 = (r[0] < r[2] ? r[2] : r[0]) + dx;
    int32_t y0 = (r[1] < r[3] ? r[1] : r[3]) + dy, y1 = (r[1] < r[3] ? r[3] : r[1]) + dy;
    done_value(c, x0 < t.clip[2] && x1 > t.clip[0] && y0 < t.clip[3] && y1 > t.clip[1]);
}

/* NtGdiGetCharSet(hdc): MAKELONG(charset, code page): (NOT's fonts: Unicode, told as ANSI_CHARSET, 1252) */
void nt_gdi_get_char_set(struct call *c)
{
    done_value(c, gobj_get(arg(c, 0), LO_DC) ? (uint64_t)1252 << 16 : 0xFFFFFFFFu);   /* (DEFAULT_CHARSET: error) */
}

/* NtGdiGetTextCharsetInfo(hdc, FONTSIGNATURE *, flags): ANSI_CHARSET; the signature: Latin-1's */
void nt_gdi_get_text_charset_info(struct call *c)
{
    if (!gobj_get(arg(c, 0), LO_DC)) {
        done_value(c, 1);               /* (DEFAULT_CHARSET) */
        return;
    }
    uint32_t fs[6] = { 1, 0, 0, 0, 1, 0 };     /* fsUsb: Basic Latin; fsCsb: Latin 1 */
    if (arg(c, 1))
        poke(c->q.pid, arg(c, 1), fs, sizeof fs);
    done_value(c, 0);
}

/* NtGdiGetFontRealizationInfo(hdc, FONT_REALIZATION_INFO *): its size 16 (Vista's) or 24 (Windows 8's, with the
   file count, face index and simulations); the DC's font as one realization: TrueType, scalable (flags 3), the
   font's handle its instance, one file, face 0, no simulations (DirectWrite's, Qt's, browsers' font matching) */
void nt_gdi_get_font_realization_info(struct call *c)
{
    struct gobj *dc = gobj_get(arg(c, 0), LO_DC);
    uint32_t size = 0;
    if (!dc || !arg(c, 1) || peek(c->q.pid, arg(c, 1), &size, 4) || (size != 16 && size != 24)) {
        done_value(c, 0);
        return;
    }
    uint32_t b[6] = { size, 3, 0, (uint32_t)arg(c, 0) & 0xFFFFFF, 1, 0 };   /* (face index 0, simulations 0: b[5]) */
    done_value(c, poke(c->q.pid, arg(c, 1), b, size) ? 0 : 1);
}

/* NtGdiGetFontFileInfo(instance, file index, info, size, needed*), NtGdiGetFontFileData: no font file to name (NOT's
   text through the host's fonts): they fail, as notext.dll's (DirectWrite's GDI interop: its other way to a face) */
void nt_gdi_get_font_file_info(struct call *c)
{
    if (arg(c, 4)) {
        uint64_t z = 0;
        poke(c->q.pid, arg(c, 4), &z, c->wow ? 4 : 8);
    }
    done_value(c, 0);
}

/* NtGdiGetCharWidthInfo(hdc, CHWIDTHINFO *): (fails: the caller's defaults, edit controls' margins) */
void nt_gdi_get_char_width_info(struct call *c)
{
    done_value(c, 0);
}

/* a region's bounding rectangle (its complexity: 1 null, 2 simple, 3 complex; 0: no region) */
int gdi_region_rect(uint64_t hrgn, int32_t r[4])
{
    return region_rect(hrgn, r);
}

/* window regions (SetWindowRgn): a region's rectangles (a copy; 0: no region), a new region of the process
   with a set (taken), a region's set replaced (taken), a region gone (the system's to delete) */
struct rset *gdi_region_rects(uint64_t h)
{
    return region_get(h);
}

uint64_t gdi_region_new(int pid, struct rset *rs)
{
    uint64_t h = rs ? region_make(pid) : 0;
    if (h)
        region_put(h, rs);
    else
        rs_free(rs);
    return h;
}

int gdi_region_replace(uint64_t h, struct rset *rs)
{
    return region_put(h, rs);
}

void gdi_region_drop(uint64_t h)
{
    if (gobj_get(h, LO_REGION))
        gobj_free(h);
}

/* a region made the rectangle r (empty: a null region); 0: no region */
int gdi_region_set_rect(uint64_t hrgn, const int32_t r[4])
{
    struct gobj *o = gobj_get(hrgn, LO_REGION);
    uint8_t *ra = o ? attr_ptr(o->pid, o->attr) : 0;
    if (!ra)
        return 0;
    int empty = r[0] >= r[2] || r[1] >= r[3];
    int32_t z[4] = { 0, 0, 0, 0 };
    rs_free(o->rs);
    o->rs = 0;
    memcpy(ra + W32K_RGN_ATTR_Rect, empty ? z : r, 16);
    *(uint32_t *)(ra + W32K_RGN_ATTR_iComplexity) = empty ? 1 : 2;
    *(uint32_t *)(ra + W32K_RGN_ATTR_AttrFlags) |= 0x10;
    return 1;
}

/* the pixels of a window's client rectangle a (client coordinates) moved by dx, dy, kept within a */
void gdi_scroll(uint32_t w, const int32_t a[4], int32_t dx, int32_t dy)
{
    if (verbose > 1)
        fprintf(stderr, "not:   gdi_scroll w %#x %d,%d-%d,%d %d %d\n", w, a[0], a[1], a[2], a[3], dx, dy);
    uint32_t top = top_of(w);
    struct surf *s = surf_of(top, 1);
    if (!s)
        return;
    int32_t *tr = rc(top, 0), *cr = rc(w, 1), ox = cr[0] - tr[0], oy = cr[1] - tr[1];
    int32_t b[4] = { ox + a[0], oy + a[1], ox + a[2], oy + a[3] };
    if (b[0] < ox) b[0] = ox;
    if (b[1] < oy) b[1] = oy;
    if (b[2] > ox + cr[2] - cr[0]) b[2] = ox + cr[2] - cr[0];
    if (b[3] > oy + cr[3] - cr[1]) b[3] = oy + cr[3] - cr[1];
    if (b[0] < 0) b[0] = 0;
    if (b[1] < 0) b[1] = 0;
    if (b[2] > (int32_t)s->width) b[2] = (int32_t)s->width;
    if (b[3] > (int32_t)s->height) b[3] = (int32_t)s->height;
    int32_t d[4] = { b[0] + dx, b[1] + dy, b[2] + dx, b[3] + dy };    /* (where b goes, within b) */
    for (int i = 0; i < 2; i++)
        if (d[i] < b[i]) d[i] = b[i];
    for (int i = 2; i < 4; i++)
        if (d[i] > b[i]) d[i] = b[i];
    if (d[0] >= d[2] || d[1] >= d[3])
        return;
    size_t n = (size_t)(d[2] - d[0]) * sizeof *s->px;
    if (dy > 0)
        for (int32_t y = d[3] - 1; y >= d[1]; y--)
            memmove(&s->px[(size_t)y * s->width + (size_t)d[0]], &s->px[(size_t)(y - dy) * s->width + (size_t)(d[0] - dx)], n);
    else
        for (int32_t y = d[1]; y < d[3]; y++)
            memmove(&s->px[(size_t)y * s->width + (size_t)d[0]], &s->px[(size_t)(y - dy) * s->width + (size_t)(d[0] - dx)], n);
    display_damage(top, d);
}

/* ---- fonts a program adds (ticket 0103; nt_font.c, parsed by nt_fontd.c's helper) ---- */

#define FR_PRIVATE 0x10

/* the '|'-separated NT names gdi32 passes (cwc characters at addr), each as a Linux path, to fn; its sum */
static int each_font_file(struct call *c, uint64_t addr, uint64_t cwc, int (*fn)(const char *, int), int pid)
{
    char names[8192], lin[4096];
    if (!cwc || cwc > 2048 || read_wstr(c, addr, (uint32_t)cwc * 2, names, sizeof names))
        return 0;
    int sum = 0;
    for (char *p = names, *bar; *p; p = bar ? bar + 1 : p + strlen(p)) {
        bar = strchr(p, '|');
        if (bar)
            *bar = 0;
        if (*p && !nt_to_linux(p, lin, sizeof lin))
            sum += fn(lin, pid);
        if (!bar)
            break;
    }
    return sum;
}

/* NtGdiAddFontResourceW(files, cwc, count, flags, pid/tid, design vector): the faces added (0: none) */
void nt_gdi_add_font_resource_w(struct call *c)
{
    int pid = (arg(c, 3) & FR_PRIVATE) ? c->q.pid : 0;
    done_value(c, (uint64_t)each_font_file(c, arg(c, 0), arg(c, 1), font_add_file, pid));
}

/* NtGdiRemoveFontResourceW(the same): TRUE if any was there */
void nt_gdi_remove_font_resource_w(struct call *c)
{
    int pid = (arg(c, 3) & FR_PRIVATE) ? c->q.pid : 0;
    done_value(c, each_font_file(c, arg(c, 0), arg(c, 1), font_remove_file, pid) > 0);
}

/* NtGdiAddFontMemResourceEx(bytes, size, design vector, its size, DWORD *faces): a handle (0: none) */
void nt_gdi_add_font_mem_resource_ex(struct call *c)
{
    uint64_t n = (uint32_t)arg(c, 1), mem = 0;
    uint8_t *b = n >= 12 && n <= (64u << 20) ? malloc(n) : 0;
    uint32_t faces = 0;
    if (b && !peek(c->q.pid, arg(c, 0), b, n))
        faces = (uint32_t)font_add_mem(b, n, c->q.pid, &mem);
    free(b);
    if (!faces || (arg(c, 4) && poke(c->q.pid, arg(c, 4), &faces, 4))) {
        if (faces)
            font_remove_mem(mem, c->q.pid);
        done_value(c, 0);
        return;
    }
    done_value(c, mem);
}

/* NtGdiRemoveFontMemResourceEx(handle) */
void nt_gdi_remove_font_mem_resource_ex(struct call *c)
{
    done_value(c, (uint64_t)font_remove_mem(arg(c, 0), c->q.pid));
}

/* NtGdiGetFontResourceInfoInternalW(file, cwc, count, room, DWORD *bytes, buffer, type): what an added
   file holds, as ReactOS's win32k answers: 0 its faces' count, 1 its title ("Family Style & ..."), 2 its
   faces' LOGFONTWs, 3 a 1, 4 its path */
void nt_gdi_get_font_resource_info_internal_w(struct call *c)
{
    char name[8192], lin[4096];
    uint64_t cwc = arg(c, 1);
    uint32_t room = (uint32_t)arg(c, 3), type = (uint32_t)arg(c, 6), size = 0;
    uint16_t fam[64][32], sty[64][32];
    int wt[64], it[64], cs[64], pf[64], n = 0;
    if (cwc && cwc <= 2048 && !read_wstr(c, arg(c, 0), (uint32_t)cwc * 2, name, sizeof name) &&
        !nt_to_linux(name, lin, sizeof lin))
        n = font_file_faces(lin, c->q.pid, fam, sty, wt, it, cs, pf, 64);
    if (!n) {
        done_value(c, 0);
        return;
    }
    uint8_t *o = calloc(1, 64 * 92 + 8192);
    if (!o) {
        done_value(c, 0);
        return;
    }
    if (type == 0 || type == 3) {
        size = 4;
        *(uint32_t *)o = type ? 1 : (uint32_t)n;
    } else if (type == 1) {
        uint16_t *w = (uint16_t *)o;
        int k = 0;
        for (int i = 0; i < n && k < 3000; i++) {
            if (i)
                w[k++] = ' ', w[k++] = '&', w[k++] = ' ';
            for (int j = 0; j < 32 && fam[i][j]; j++)
                w[k++] = fam[i][j];
            static const uint16_t reg[] = { 'R', 'e', 'g', 'u', 'l', 'a', 'r', 0 };
            int regular = 1;
            for (int j = 0; j < 8; j++)
                if ((sty[i][j] | 0x20) != (reg[j] | 0x20) && !(j == 7 && !sty[i][j]))
                    regular = 0;
            if (sty[i][0] && !regular) {
                w[k++] = ' ';
                for (int j = 0; j < 32 && sty[i][j]; j++)
                    w[k++] = sty[i][j];
            }
        }
        w[k++] = 0, w[k++] = 0;
        size = (uint32_t)k * 2;
    } else if (type == 2) {
        for (int i = 0; i < n; i++) {
            uint8_t *l = o + 92 * i;                    /* LOGFONTW */
            *(int32_t *)(l + 16) = wt[i];
            l[20] = (uint8_t)it[i], l[23] = (uint8_t)cs[i];
            l[24] = 7 /* OUT_TT_ONLY_PRECIS */, l[27] = (uint8_t)pf[i];
            memcpy(l + 28, fam[i], 64);
            ((uint16_t *)(l + 28))[31] = 0;
        }
        size = (uint32_t)n * 92;
    } else if (type == 4 && !strncmp(name, "\\??\\", 4)) {
        char *p = name + 4;
        int k = 0;
        for (; *p && k < 4000; p++)
            ((uint16_t *)o)[k++] = (uint8_t)*p;         /* (ASCII's; the rest as bytes) */
        size = (uint32_t)(k + 1) * 2;
    } else {
        free(o);
        done_value(c, 0);
        return;
    }
    uint32_t ret = 1, said = size;
    if (room && arg(c, 5)) {
        if (room >= size) {
            if (poke(c->q.pid, arg(c, 5), o, size))
                ret = 0;
        } else if (type == 1 || type == 2)
            said = 1024;                                /* (win32k's, "confirmed") */
    }
    free(o);
    if (arg(c, 4) && poke(c->q.pid, arg(c, 4), &said, 4))
        ret = 0;
    done_value(c, ret);
}

/* NtGdiGetDCDword(hdc, which, DWORD *): one of a DC's numbers (GETDCDWORD; gdi32's GetObjectType asks
   whether it is a memory DC, GetMapMode-alikes the rest) */
void nt_gdi_get_dc_dword(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    uint32_t v = 0;
    if (!a || !arg(c, 2)) {
        done_value(c, 0);
        return;
    }
    switch ((uint32_t)arg(c, 1)) {
    case 0: break;                                          /* GdiGetJournal */
    case 1: v = *(uint32_t *)(a + W32K_DC_ATTR_lRelAbs); break;
    case 2: v = *(uint32_t *)(a + W32K_DC_ATTR_lBreakExtra); break;
    case 3: v = *(uint32_t *)(a + W32K_DC_ATTR_cBreak); break;
    case 4: v = dc->arcdir ? (uint32_t)dc->arcdir : 1; break;   /* GdiGetArcDirection: SetArcDirection's */
    case 5: v = (uint32_t)dc->nsaves; break;                /* GdiGetEMFRestorDc */
    case 6: v = 0; break;                                   /* GdiGetFontLanguageInfo: nothing special */
    case 7: v = dc->memory ? 1 : 0; break;                  /* GdiGetIsMemDc: DCTYPE_MEMORY */
    case 8: v = *(uint32_t *)(a + W32K_DC_ATTR_iMapMode); break;
    case 9: v = *(uint32_t *)(a + W32K_DC_ATTR_lTextExtra); break;
    default:
        done_value(c, 0);
        return;
    }
    done_value(c, !poke(c->q.pid, arg(c, 2), &v, 4));
}

/* NtGdiGetAndSetDCDword(hdc, which, value, DWORD *previous): one of a DC's numbers set, the old one told
   (GETSETDCDWORD; ReactOS's gdi32's SetMapMode, SetArcDirection, SetRelAbs: wxWidgets sets them often). A map
   mode is kept, not applied: NOT draws in MM_TEXT's device units */
void nt_gdi_get_and_set_dc_dword(struct call *c)
{
    struct gobj *dc;
    uint8_t *a = dc_attr(c, arg(c, 0), &dc);
    uint32_t in = (uint32_t)arg(c, 2), v = 0;
    if (!a || !arg(c, 3)) {
        done_value(c, 0);
        return;
    }
#define SWAP(off) (v = *(uint32_t *)(a + (off)), *(uint32_t *)(a + (off)) = in)
    switch ((uint32_t)arg(c, 1)) {
    case 1: v = 0; break;                                   /* GdiGetSetEPSPrintingEscape: none */
    case 2: v = 1; break;                                   /* GdiGetSetCopyCount: a display's one copy */
    case 3: SWAP(W32K_DC_ATTR_lTextAlign); *(uint32_t *)(a + W32K_DC_ATTR_flTextAlign) = in; break;
    case 4: SWAP(W32K_DC_ATTR_lRelAbs); break;
    case 5: SWAP(W32K_DC_ATTR_lTextExtra); break;
    case 6: v = 0; break;                                   /* GdiGetSetSelectFont */
    case 7:                                                 /* GdiGetSetMapperFlagsInternal */
        if (in & ~1u) {
            done_value(c, 0);
            return;
        }
        SWAP(W32K_DC_ATTR_flFontMapper);
        break;
    case 8:                                                 /* GdiGetSetMapMode: MM_TEXT .. MM_ANISOTROPIC */
        if (in < 1 || in > 8) {
            done_value(c, 0);
            return;
        }
        SWAP(W32K_DC_ATTR_iMapMode);
        if (!v)
            v = 1;
        break;
    case 9:                                                 /* GdiGetSetArcDirection: 1 AD_COUNTERCLOCKWISE, 2 CLOCKWISE */
        if (in != 1 && in != 2) {
            done_value(c, 0);
            return;
        }
        v = dc->arcdir ? (uint32_t)dc->arcdir : 1;
        dc->arcdir = (int)in;
        break;
    default:
        done_value(c, 0);
        return;
    }
#undef SWAP
    done_value(c, !poke(c->q.pid, arg(c, 3), &v, 4));
}

/* NtGdiExtEscape(hdc, driver, its length, escape, in size, in, out size, out): a display driver's own
   requests (opengl32 asks for an ICD: OPENGL_GETINFO). NOT's display has none: 0, not supported */
void nt_gdi_ext_escape(struct call *c)
{
    done_value(c, 0);
}

/* NtGdiGetDeviceGammaRamp(hdc, WORD[3][256]): the display's gamma ramp. NOT's displays apply none: the
   identity (wined3d keeps it to restore) */
void nt_gdi_get_device_gamma_ramp(struct call *c)
{
    uint16_t ramp[3][256];
    for (int i = 0; i < 256; i++)
        ramp[0][i] = ramp[1][i] = ramp[2][i] = (uint16_t)(i * 257);
    done_value(c, arg(c, 1) && !poke(c->q.pid, arg(c, 1), ramp, sizeof ramp));
}

/* NtGdiSetDeviceGammaRamp(hdc, WORD[3][256]): NOT's displays apply no gamma: the identity is what they have
   (TRUE: wined3d restores it so), another ramp they cannot apply (FALSE, as a device without gamma says) */
void nt_gdi_set_device_gamma_ramp(struct call *c)
{
    uint16_t ramp[3][256];
    if (!arg(c, 1) || peek(c->q.pid, arg(c, 1), ramp, sizeof ramp)) {
        done_value(c, 0);
        return;
    }
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 256; i++)
            if (ramp[k][i] >> 8 != i) {
                done_value(c, 0);
                return;
            }
    done_value(c, 1);
}

/* NtGdiArcInternal(type, hdc, l, t, r, b, xstart, ystart, xend, yend): an arc of the ellipse in the rectangle,
   counterclockwise from the ray through the start point to the ray through the end one (both whole: the
   same ray, the whole ellipse). type 0 Arc, 1 ArcTo (a line from the current position to its start; its end
   the new one), 2 Chord (closed by a line, the brush inside), 3 Pie (closed through the centre) */
void nt_gdi_arc_internal(struct call *c)
{
    uint32_t type = (uint32_t)arg(c, 0);
    struct gobj *dc = gobj_get(arg(c, 1), LO_DC);
    uint8_t *a = dc ? attr_ptr(dc->pid, dc->attr) : 0;
    struct pen p;
    uint32_t br;
    struct dcinfo di;
    struct canvas v;
    if (!a || type > 3 || dc_tools(dc, &p, &br, &di) || canvas_of(dc, &v, &di)) {
        done_value(c, 0);
        return;
    }
    int32_t l = (int32_t)arg(c, 2), t = (int32_t)arg(c, 3), r = (int32_t)arg(c, 4), b = (int32_t)arg(c, 5);
    if (l > r) { int32_t k = l; l = r; r = k; }
    if (t > b) { int32_t k = t; t = b; b = k; }
    double cx = (l + r - 1) / 2.0, cy = (t + b - 1) / 2.0, ax = (r - l - 1) / 2.0, ay = (b - t - 1) / 2.0;
    if (ax < 0.5 || ay < 0.5) {
        canvas_done(&v);
        done_value(c, 1);
        return;
    }
    double a0 = atan2(-((int32_t)arg(c, 7) - cy) / ay, ((int32_t)arg(c, 6) - cx) / ax),
           a1 = atan2(-((int32_t)arg(c, 9) - cy) / ay, ((int32_t)arg(c, 8) - cx) / ax);
    if (a1 <= a0)
        a1 += 2 * M_PI;
    int n = (int)((a1 - a0) * (ax > ay ? ax : ay) / 2) + 2;       /* (a point every two pixels or so) */
    if (n > 4096)
        n = 4096;
    int32_t *pt = malloc(sizeof *pt * 2 * (n + 2));
    if (!pt) {
        canvas_done(&v);
        done_value(c, 0);
        return;
    }
    int m = 0;
    for (int i = 0; i <= n; i++, m++) {
        double th = a0 + (a1 - a0) * i / n;
        pt[2 * m] = (int32_t)lround(cx + ax * cos(th));
        pt[2 * m + 1] = (int32_t)lround(cy - ay * sin(th));
    }
    if (type == 3) {                    /* (the pie's centre) */
        pt[2 * m] = (int32_t)lround(cx), pt[2 * m + 1] = (int32_t)lround(cy);
        m++;
    }
    if (type >= 2 && br != ~0u) {
        uint32_t cnt = (uint32_t)m;
        poly_fill_n(&v, pt, &cnt, 1, br, p.rop2, 0);
    }
    int32_t *cur = (int32_t *)(a + W32K_DC_ATTR_ptlCurrent);
    if (p.color != ~0u) {
        int phase = 0;
        if (type == 1)
            line(&v, cur[0], cur[1], pt[0], pt[1], &p, &phase);
        for (int i = 0; i + 1 < m; i++)
            line(&v, pt[2 * i], pt[2 * i + 1], pt[2 * i + 2], pt[2 * i + 3], &p, &phase);
        if (type >= 2)
            line(&v, pt[2 * (m - 1)], pt[2 * (m - 1) + 1], pt[0], pt[1], &p, &phase);
    }
    if (type == 1)
        cur[0] = pt[2 * n], cur[1] = pt[2 * n + 1];
    free(pt);
    canvas_done(&v);
    done_value(c, 1);
}

/* NOT's win32k (ticket 0084, M4): cursors and icons. user32 makes them
   itself (LoadCursor, LoadImage, CreateIconIndirect: their bitmaps through
   gdi32) and hands win32k what it made: NtUserxCreateEmptyCurObject, then
   NtUserSetCursorIconData (its module and resource name, hotspot, size,
   bitmaps). Each is an object in the desktop's heap (PROCMARKHEAD: user32
   reads its handle back from a class's spcur and spicn) under a USER
   handle of TYPE_CURSOR. LR_SHARED ones (the system's cursors: user32.dll's
   own resources) are found again by NtUserFindExistingCursorIcon.
   The cursor shown is the host's: Windows' standard cursors (IDC_ARROW,
   IBEAM, WAIT, the sizes, HAND...) are the host's cursors of those names
   (X's cursor font names, BKM_CURSOR); others: the arrow, for now. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "w32k.h"
#include "w32k_backend.h"

#define TYPE_CURSOR 3
#define CURSORF_FROMRESOURCE 0x1u
#define CURSORF_LRSHARED 0x4u
#define OBJ_SIZE 48                     /* (PROCMARKHEAD: h first) */

#define NCUR 1024
static struct cur {
    uint64_t h;
    uint32_t obj;
    int pid;
    uint32_t flags;
    char module[64];                    /* (its base name, lower case) */
    uint32_t rsrc;                      /* an integer resource (0: a named one, or none) */
    char rname[64];
    int16_t hx, hy;
    uint32_t cx, cy, rt;
    uint64_t mask, color, alpha;        /* (alpha: a 32-bit icon's, premultiplied) */
    const char *std;                    /* the host's cursor of that name; 0: not a standard one */
} curs[NCUR];

static struct cur *cur_of(uint64_t h)
{
    if (!h)
        return 0;
    for (int i = 0; i < NCUR; i++)
        if (curs[i].h && (curs[i].h & 0xFFFF) == (h & 0xFFFF))
            return &curs[i];
    return 0;
}

static struct cur *cur_new(int pid)
{
    struct cur *k = 0;
    for (int i = 0; i < NCUR && !k; i++)
        if (!curs[i].h)
            k = &curs[i];
    uint32_t o = k ? w32k_alloc(OBJ_SIZE) : 0;
    uint64_t h = o ? w32k_handle_new(TYPE_CURSOR, o) : 0;
    if (!h) {
        if (o)
            w32k_free(o);
        return 0;
    }
    memset(k, 0, sizeof *k);
    memset(AREA(o), 0, OBJ_SIZE);
    A64(o) = h;
    k->h = h, k->obj = o, k->pid = pid;
    return k;
}

static void cur_free(struct cur *k)
{
    w32k_handle_free(k->h);
    w32k_free(k->obj);
    memset(k, 0, sizeof *k);
}

/* Windows' system cursors (OCR_*, user32.dll's resources) and the host's of the same look */
static const struct { uint32_t id; const char *name; } stds[] = {
    { 32512, "left_ptr" }, { 32513, "xterm" }, { 32514, "watch" }, { 32515, "crosshair" }, { 32516, "sb_up_arrow" },
    { 32642, "bottom_right_corner" }, { 32643, "bottom_left_corner" }, { 32644, "sb_h_double_arrow" },
    { 32645, "sb_v_double_arrow" }, { 32646, "fleur" }, { 32648, "circle" }, { 32649, "hand2" },
    { 32650, "watch" }, { 32651, "question_arrow" },
};

static const char *std_name(uint32_t id)
{
    for (size_t i = 0; i < sizeof stds / sizeof stds[0]; i++)
        if (stds[i].id == id)
            return stds[i].name;
    return 0;
}

/* a UNICODE_STRING the caller holds: an integer resource (its Buffer below 0x10000) or a name (lower case) */
static int ustr_arg(struct call *c, uint64_t at, uint32_t *id, char *buf, size_t n)
{
    *id = 0, buf[0] = 0;
    struct { uint16_t len, max; uint32_t pad; uint64_t p; } u;
    if (!at || peek(c->q.pid, at, &u, sizeof u))
        return -1;
    if (u.p < 0x10000) {
        *id = (uint32_t)u.p;
        return 0;
    }
    uint16_t w[64];
    size_t k = u.len / 2 < 63 ? u.len / 2 : 63;
    if (peek(c->q.pid, u.p, w, k * 2))
        return -1;
    for (size_t i = 0; i < k && i + 1 < n; i++) {
        char ch = w[i] < 128 ? (char)w[i] : '?';
        buf[i] = ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch;
        buf[i + 1] = 0;
    }
    return 0;
}

static const char *base(const char *p)
{
    const char *b = strrchr(p, '\\');
    return b ? b + 1 : p;
}

/* NtUserxCreateEmptyCurObject (NtUserCallOneParam): its handle */
uint64_t cursor_create_empty(struct call *c)
{
    struct cur *k = cur_new(c->q.pid);
    return k ? k->h : 0;
}

/* NtUserSetCursorIconData(h, module, resource name, CURSORDATA *) */
void nt_user_set_cursor_icon_data(struct call *c)
{
    struct cur *k = cur_of(arg(c, 0));
    uint8_t d[W32K_CURSORDATA_SIZE];
    if (!k || peek(c->q.pid, arg(c, 3), d, sizeof d)) {
        done_value(c, 0);
        return;
    }
    char mod[64];
    uint32_t dummy;
    if (arg(c, 1) && !ustr_arg(c, arg(c, 1), &dummy, mod, sizeof mod))
        snprintf(k->module, sizeof k->module, "%s", base(mod));
    if (arg(c, 2))
        ustr_arg(c, arg(c, 2), &k->rsrc, k->rname, sizeof k->rname);
    k->flags = *(uint32_t *)(d + W32K_CURSORDATA_CURSORF_flags);
    k->rt = *(uint16_t *)(d + W32K_CURSORDATA_rt);
    k->hx = *(int16_t *)(d + W32K_CURSORDATA_xHotspot);
    k->hy = *(int16_t *)(d + W32K_CURSORDATA_yHotspot);
    k->cx = *(uint32_t *)(d + W32K_CURSORDATA_cx);
    k->cy = *(uint32_t *)(d + W32K_CURSORDATA_cy);
    k->mask = *(uint64_t *)(d + W32K_CURSORDATA_hbmMask);
    k->color = *(uint64_t *)(d + W32K_CURSORDATA_hbmColor);
    k->alpha = *(uint64_t *)(d + W32K_CURSORDATA_hbmAlpha);
    k->std = !strcmp(k->module, "user32.dll") || !k->module[0] ? std_name(k->rsrc) : 0;
    if (verbose)
        fprintf(stderr, "not: cursor %#llx: %s %u%s %ux%u hot %d %d alpha %#llx%s\n", (unsigned long long)k->h, k->module, k->rsrc,
                k->rname, k->cx, k->cy, k->hx, k->hy, (unsigned long long)k->alpha, k->std ? " (standard)" : "");
    done_value(c, 1);
}

/* NtUserFindExistingCursorIcon(module, resource name, FINDEXISTINGCURICONPARAM *): a shared one loaded before */
void nt_user_find_existing_cursor_icon(struct call *c)
{
    char mod[64], name[64];
    uint32_t id, dummy;
    uint8_t p[W32K_FINDEXISTINGCURICONPARAM_SIZE];
    if (ustr_arg(c, arg(c, 0), &dummy, mod, sizeof mod) || ustr_arg(c, arg(c, 1), &id, name, sizeof name) ||
        peek(c->q.pid, arg(c, 2), p, sizeof p)) {
        done_value(c, 0);
        return;
    }
    uint32_t cx = *(uint32_t *)(p + W32K_FINDEXISTINGCURICONPARAM_cx), cy = *(uint32_t *)(p + W32K_FINDEXISTINGCURICONPARAM_cy);
    for (int i = 0; i < NCUR; i++) {
        struct cur *k = &curs[i];
        if (k->h && (k->flags & CURSORF_LRSHARED) && !strcmp(k->module, base(mod)) && k->rsrc == id &&
            !strcmp(k->rname, name) && (!cx || cx == k->cx) && (!cy || cy == k->cy)) {
            done_value(c, k->h);
            return;
        }
    }
    done_value(c, 0);
}

/* NtUserDestroyCursor(h, force): shared ones stay (as Windows: DestroyCursor on them succeeds) */
void nt_user_destroy_cursor(struct call *c)
{
    struct cur *k = cur_of(arg(c, 0));
    if (!k) {
        done_value(c, 0);
        return;
    }
    if (!(k->flags & CURSORF_LRSHARED) || arg(c, 1))
        cur_free(k);
    done_value(c, 1);
}

/* NtUserGetIconSize(h, step, &cx, &cy) */
void nt_user_get_icon_size(struct call *c)
{
    struct cur *k = cur_of(arg(c, 0));
    int32_t cx = k ? (int32_t)k->cx : 0, cy = k ? (int32_t)k->cy : 0;
    done_value(c, k && !poke(c->q.pid, arg(c, 2), &cx, 4) && !poke(c->q.pid, arg(c, 3), &cy, 4));
}

/* NtUserGetIconInfo(h, ICONINFO *, module, resource name, &bpp, internal): its bitmaps themselves */
void nt_user_get_icon_info(struct call *c)
{
    struct cur *k = cur_of(arg(c, 0));
    uint8_t ii[32] = { 0 };
    if (!k) {
        done_value(c, 0);
        return;
    }
    *(uint32_t *)ii = k->rt != 1;       /* fIcon (RT_CURSOR is 1) */
    *(uint32_t *)(ii + 4) = (uint32_t)k->hx, *(uint32_t *)(ii + 8) = (uint32_t)k->hy;
    if (arg(c, 1)) {                    /* (the bitmaps: copies, the caller's to delete, as win32k's) */
        *(uint64_t *)(ii + 16) = gdi_bitmap_copy(c->q.pid, k->mask);
        *(uint64_t *)(ii + 24) = gdi_bitmap_copy(c->q.pid, k->color);
        if (poke(c->q.pid, arg(c, 1), ii, sizeof ii)) {
            done_value(c, 0);
            return;
        }
    }
    if (arg(c, 4)) {                    /* the colour bitmap's bpp (NOT's: 32) */
        uint32_t bpp = 32;
        poke(c->q.pid, arg(c, 4), &bpp, 4);
    }
    /* the module's name, as win32k: too small a buffer gets the size needed
       (Length 0, MaximumLength the bytes with the terminator); none: FALSE */
    struct { uint16_t len, max; uint32_t pad; uint64_t p; } u;
    if (arg(c, 2)) {
        size_t n = strlen(k->module);
        if (!n || peek(c->q.pid, arg(c, 2), &u, sizeof u)) {
            done_value(c, 0);
            return;
        }
        uint16_t need = (uint16_t)((n + 1) * 2), w[65];
        if (u.max < need) {
            u.len = 0, u.max = need;
        } else {
            for (size_t i = 0; i <= n; i++)
                w[i] = (uint8_t)k->module[i];
            if (poke(c->q.pid, u.p, w, need)) {
                done_value(c, 0);
                return;
            }
            u.len = (uint16_t)(n * 2);
        }
        if (poke(c->q.pid, arg(c, 2), &u, 4)) {
            done_value(c, 0);
            return;
        }
    }
    /* the resource's name: an integer one in Buffer itself, a string one as the module's */
    if (arg(c, 3)) {
        size_t n = strlen(k->rname);
        if (!k->rsrc && !n) {
            done_value(c, 0);
            return;
        }
        if (peek(c->q.pid, arg(c, 3), &u, sizeof u)) {
            done_value(c, 0);
            return;
        }
        if (k->rsrc) {
            u.len = u.max = 0, u.p = k->rsrc;
            if (poke(c->q.pid, arg(c, 3), &u, sizeof u)) {
                done_value(c, 0);
                return;
            }
        } else {
            uint16_t need = (uint16_t)((n + 1) * 2), w[65];
            if (u.max < need) {
                u.len = 0, u.max = need;
            } else {
                for (size_t i = 0; i <= n; i++)
                    w[i] = (uint8_t)k->rname[i];
                if (poke(c->q.pid, u.p, w, need)) {
                    done_value(c, 0);
                    return;
                }
                u.len = (uint16_t)(n * 2);
            }
            if (poke(c->q.pid, arg(c, 3), &u, 4)) {
                done_value(c, 0);
                return;
            }
        }
    }
    done_value(c, 1);
}

/* NtUserGetCursorFrameInfo(h, step, &rate, &steps): one frame */
void nt_user_get_cursor_frame_info(struct call *c)
{
    uint32_t zero = 0, one = 1;
    struct cur *k = cur_of(arg(c, 0));
    if (k) {
        if (arg(c, 2))
            poke(c->q.pid, arg(c, 2), &zero, 4);
        if (arg(c, 3))
            poke(c->q.pid, arg(c, 3), &one, 4);
    }
    done_value(c, k ? k->h : 0);
}

/* ---- the cursor shown ---- */

static uint64_t current;                /* (SetCursor's; GetCursor) */

/* a system cursor by OCR_* id (DefWindowProc's): one shared object each */
uint64_t cursor_system(uint32_t id)
{
    for (int i = 0; i < NCUR; i++)
        if (curs[i].h && !curs[i].pid && curs[i].rsrc == id && curs[i].std)
            return curs[i].h;
    struct cur *k = std_name(id) ? cur_new(0) : 0;
    if (!k)
        return 0;
    snprintf(k->module, sizeof k->module, "user32.dll");
    k->rsrc = id;
    k->flags = CURSORF_LRSHARED;
    k->rt = 1;
    k->cx = k->cy = 32;
    k->std = std_name(id);
    return k->h;
}

/* SetCursor's: the old one */
uint64_t cursor_set(uint64_t h)
{
    uint64_t old = current;
    struct cur *k = cur_of(h);
    current = k ? k->h : 0;
    if (current)                        /* (none: the host's own stays; custom ones: the arrow, for now) */
        display_cursor(k->std ? k->std : "left_ptr");
    return old;
}

uint64_t cursor_current(void)
{
    return current;
}

/* a class's cursor or icon: its object (spcur, spicn), 0: none */
uint64_t cursor_obj(uint64_t h)
{
    struct cur *k = cur_of(h);
    return k ? SP(k->obj) : 0;
}

uint64_t cursor_handle(uint64_t sp)
{
    return sp ? A64(OFF(sp)) : 0;
}

/* NtUserSetCursor(h): the old one */
void nt_user_set_cursor(struct call *c)
{
    uint64_t old = cursor_set(arg(c, 0));
    display_flush();
    done_value(c, old);
}

/* a process gone: its own (not the shared ones: others may hold their handles) */
void cursor_process_gone(int pid)
{
    for (int i = 0; i < NCUR; i++)
        if (curs[i].h && curs[i].pid == pid && !(curs[i].flags & CURSORF_LRSHARED))
            cur_free(&curs[i]);
}

/* NtUserDrawIconEx(hdc, x, y, hIcon, cx, cy, step, hbrFlickerFreeDraw, flags, bMetaHDC, pDIXData): drawn by its
   bitmaps; cx, cy 0: its own size (DI_DEFAULTSIZE: the system's icon size) */
void nt_user_draw_icon_ex(struct call *c)
{
    struct cur *k = cur_of(arg(c, 3));
    uint32_t flags = (uint32_t)arg(c, 8);
    int32_t cx = (int32_t)arg(c, 4), cy = (int32_t)arg(c, 5);
    if (!k || !(flags & 3)) {
        done_value(c, 0);
        return;
    }
    if (!cx)
        cx = flags & 8 /* DI_DEFAULTSIZE */ ? 32 : (int32_t)k->cx;
    if (!cy)
        cy = flags & 8 ? 32 : (int32_t)k->cy;
    done_value(c, (uint64_t)gdi_draw_icon(arg(c, 0), (int32_t)arg(c, 1), (int32_t)arg(c, 2), cx, cy, k->color, k->mask,
                                          k->alpha, flags, arg(c, 7)));
}

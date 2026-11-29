/* Rainyday x86-64: the console on the screen. The loader leaves either a
   linear framebuffer (UEFI's GOP, through GRUB's Multiboot2 tag) or the
   EGA text screen (BIOS); characters are kept in a grid, and a cell is
   drawn again only when it changes. Output goes here as well as to the
   serial line, and is read as a Linux console would read it: UTF-8, and
   the VT100/ECMA-48 controls that shells and editors use (cursor moves,
   erasing, a scrolling region, inserting and deleting, colours). */
#include <stdint.h>
#include "asm/io.h"
#include "screen.h"
#include "../../mm.h"
#include "../../multiboot.h"
#include "../../tty.h"
#include "../../kprintf.h"
#include "../../dev/font.h"
#include "../../lib/string.h"
#include "../../kmalloc.h"
#include "../../console.h"

#define MAXCOLS 256
#define MAXROWS 128

enum { OFF, PIXELS, TEXT };
static int mode;
static uint8_t *fb;
static uint32_t pitch, bytespp;
static uint32_t width, height;          /* in pixels (PIXELS) */
static uint8_t rpos, gpos, bpos, rsize, gsize, bsize;
static uint64_t attached;               /* the driver's buffer the screen is on (screen_attach), or 0 */
static int scale, cellw, cellh;
static int cols, rows;
static uint32_t palette[16];

/* a cell: the character (0: one the font lacks) and its colours, the
   foreground (ANSI order, 8+ bright) in bits 8..11, the background above */

/* a console's text and how it is being written: each console has its
   own; the screen shows one (shown), and draws as the one written to (vt)
   changes only when that is it */
struct vtstate {
    uint16_t *grid;                     /* rows x cols cells */
    int cx, cy;                         /* the cursor */
    int wrap_next;                      /* the last column was written: wrap before the next */
    int top, bottom;                    /* the scrolling region, inclusive */
    int fg, bg, bold, reverse;
    uint8_t attr;
    int show_cursor;
    int graphics;                       /* KD_GRAPHICS: a program draws (/dev/fb0); the grid is kept, not drawn */
    int saved_x, saved_y, saved_fg, saved_bg, saved_bold, saved_rev;
    int state;
    int par[8], npar, priv;
    int utf_left;                       /* continuation bytes still to come */
    char reply[24];                     /* an answer to a query, typed in after the output */
};

static uint16_t grid1[MAXROWS * MAXCOLS];
static struct vtstate vt1 = { .grid = grid1, .fg = 7, .attr = 0x07, .show_cursor = 1, .saved_fg = 7 };
static struct vtstate *vts[NCONS + 1] = { 0, &vt1 };
static struct vtstate *vt = &vt1;       /* the console being written */
static int shown = 1;                   /* the console on the screen */

static int on_screen(void)
{
    return vt == vts[shown] && !vt->graphics;
}

enum { S_TEXT, S_ESC, S_CSI, S_OSC };

static const uint32_t rgb[16] = {
    0x000000, 0xAA0000, 0x00AA00, 0xAA5500, 0x0000AA, 0xAA00AA, 0x00AAAA, 0xAAAAAA,
    0x555555, 0xFF5555, 0x55FF55, 0xFFFF55, 0x5555FF, 0xFF55FF, 0x55FFFF, 0xFFFFFF,
};

/* ANSI colour order to the EGA's (whose bit 0 is blue, bit 2 red) */
static uint8_t ega(int c)
{
    static const uint8_t m[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    return (uint8_t)(m[c & 7] | (c & 8));
}

static uint32_t pack_rgb(uint32_t c)
{
    uint32_t r = c >> 16 & 0xFF, g = c >> 8 & 0xFF, b = c & 0xFF;
    return (r >> (8 - rsize)) << rpos | (g >> (8 - gsize)) << gpos | (b >> (8 - bsize)) << bpos;
}

static int drawn;                       /* drawn on since screen_drawn() last asked */

static void put_pixel(uint8_t *p, uint32_t v)
{
    drawn = 1;
    if (bytespp == 4) {
        *(volatile uint32_t *)p = v;
    } else if (bytespp == 3) {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        p[2] = (uint8_t)(v >> 16);
    } else {
        *(volatile uint16_t *)p = (uint16_t)v;
    }
}

static void draw(int x, int y, int inverse)
{
    if (!on_screen())
        return;
    uint16_t v = vt->grid[y * cols + x];
    unsigned ch = v & 0xFF, f = v >> 8 & 15, b = v >> 12;
    if (inverse) {
        unsigned t = f;
        f = b;
        b = t;
    }
    if (mode == TEXT) {
        ((volatile uint16_t *)fb)[y * (pitch / 2) + x] =
            (uint16_t)((ch ? ch : 0xFE) | (ega((int)f) | (ega((int)b) & 7) << 4) << 8);
        return;
    }
    const uint8_t *g = font_glyph(ch);
    uint32_t fv = palette[f], bv = palette[b];
    for (int py = 0; py < cellh; py++) {
        int gr = py / scale - 1;        /* the glyph's row; the first is space */
        unsigned bits = gr >= 0 && gr < FONT_H ? g[gr] : 0;
        uint8_t *p = fb + (uint64_t)(y * cellh + py) * pitch + (uint64_t)x * cellw * bytespp;
        for (int px = 0; px < cellw; px++, p += bytespp) {
            int gc = px / scale;
            put_pixel(p, gc < FONT_W && (bits >> (FONT_W - 1 - gc) & 1) ? fv : bv);
        }
    }
}

static void set(int x, int y, uint16_t v)
{
    if (vt->grid[y * cols + x] != v) {
        vt->grid[y * cols + x] = v;
        draw(x, y, 0);
    }
}

static uint16_t blank(void)
{
    return (uint16_t)(' ' | (7 | (vt->attr & 0xF0)) << 8);
}

static void cursor(int on)
{
    if (!on_screen())
        return;
    if (mode == TEXT) {
        uint16_t pos = (uint16_t)(vt->cy * cols + vt->cx);
        outb(0x3D4, 0x0F);
        outb(0x3D5, (uint8_t)pos);
        outb(0x3D4, 0x0E);
        outb(0x3D5, (uint8_t)(pos >> 8));
    } else if (vt->show_cursor || !on) {
        draw(vt->cx, vt->cy, on);
    }
}

/* lines t..b move up (n > 0) or down by |n|; the ones left are cleared */
static void scroll(int t, int b, int n)
{
    uint16_t e = blank();
    if (n > 0) {
        for (int y = t; y <= b; y++)
            for (int x = 0; x < cols; x++)
                set(x, y, y + n <= b ? vt->grid[(y + n) * cols + x] : e);
    } else {
        n = -n;
        for (int y = b; y >= t; y--)
            for (int x = 0; x < cols; x++)
                set(x, y, y - n >= t ? vt->grid[(y - n) * cols + x] : e);
    }
}

static void erase(int x0, int y0, int x1, int y1)  /* inclusive, in reading order */
{
    uint16_t e = blank();
    for (int y = y0; y <= y1; y++)
        for (int x = y == y0 ? x0 : 0; x <= (y == y1 ? x1 : cols - 1); x++)
            set(x, y, e);
}

static void line_feed(void)
{
    if (vt->cy == vt->bottom)
        scroll(vt->top, vt->bottom, 1);
    else if (vt->cy < rows - 1)
        vt->cy++;
}

static void put_char(unsigned ch)
{
    if (vt->wrap_next) {
        vt->wrap_next = 0;
        vt->cx = 0;
        line_feed();
    }
    set(vt->cx, vt->cy, (uint16_t)(ch | vt->attr << 8));
    if (vt->cx == cols - 1)
        vt->wrap_next = 1;
    else
        vt->cx++;
}

static void update_attr(void)
{
    int f = vt->fg + (vt->bold && vt->fg < 8 ? 8 : 0), b = vt->bg;
    if (vt->reverse) {
        int t = f;
        f = b;
        b = t;
    }
    vt->attr = (uint8_t)(f | b << 4);
}

static void sgr(void)
{
    for (int i = 0; i < vt->npar; i++) {
        int v = vt->par[i];
        if (v == 0) {
            vt->fg = 7;
            vt->bg = vt->bold = vt->reverse = 0;
        } else if (v == 1) {
            vt->bold = 1;
        } else if (v == 22) {
            vt->bold = 0;
        } else if (v == 7) {
            vt->reverse = 1;
        } else if (v == 27) {
            vt->reverse = 0;
        } else if (v >= 30 && v <= 37) {
            vt->fg = v - 30;
        } else if (v == 39) {
            vt->fg = 7;
        } else if (v >= 40 && v <= 47) {
            vt->bg = v - 40;
        } else if (v == 49) {
            vt->bg = 0;
        } else if (v >= 90 && v <= 97) {
            vt->fg = v - 90 + 8;
        } else if (v >= 100 && v <= 107) {
            vt->bg = v - 100 + 8;
        } else if (v == 38 || v == 48) {        /* 5;n (the first 16 kept) or 2;r;g;b */
            if (i + 2 < vt->npar && vt->par[i + 1] == 5) {
                if (vt->par[i + 2] < 16)
                    *(v == 38 ? &vt->fg : &vt->bg) = vt->par[i + 2];
                i += 2;
            } else if (i + 1 < vt->npar && vt->par[i + 1] == 2) {
                i += 4;
            }
        }
    }
    update_attr();
}

static int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void reset(void)
{
    vt->fg = 7;
    vt->bg = vt->bold = vt->reverse = 0;
    update_attr();
    vt->top = 0;
    vt->bottom = rows - 1;
    vt->show_cursor = 1;
    vt->cx = vt->cy = vt->wrap_next = 0;
    erase(0, 0, cols - 1, rows - 1);
}

static void csi(int c)
{
    int p0 = vt->par[0], n = p0 ? p0 : 1;
    if (vt->priv) {                         /* ?25h / ?25l: the cursor; the rest are ignored */
        if ((c == 'h' || c == 'l') && p0 == 25)
            vt->show_cursor = c == 'h';
        return;
    }
    if (c != 'm')
        vt->wrap_next = 0;
    switch (c) {
    case 'A': vt->cy = clamp(vt->cy - n, 0, rows - 1); break;
    case 'B': case 'e': vt->cy = clamp(vt->cy + n, 0, rows - 1); break;
    case 'C': case 'a': vt->cx = clamp(vt->cx + n, 0, cols - 1); break;
    case 'D': vt->cx = clamp(vt->cx - n, 0, cols - 1); break;
    case 'E': vt->cx = 0; vt->cy = clamp(vt->cy + n, 0, rows - 1); break;
    case 'F': vt->cx = 0; vt->cy = clamp(vt->cy - n, 0, rows - 1); break;
    case 'G': case '`': vt->cx = clamp(n - 1, 0, cols - 1); break;
    case 'd': vt->cy = clamp(n - 1, 0, rows - 1); break;
    case 'H': case 'f':
        vt->cy = clamp((p0 ? p0 : 1) - 1, 0, rows - 1);
        vt->cx = clamp((vt->par[1] ? vt->par[1] : 1) - 1, 0, cols - 1);
        break;
    case 'J':
        if (p0 == 0)
            erase(vt->cx, vt->cy, cols - 1, rows - 1);
        else if (p0 == 1)
            erase(0, 0, vt->cx, vt->cy);
        else
            erase(0, 0, cols - 1, rows - 1);
        break;
    case 'K':
        if (p0 == 0)
            erase(vt->cx, vt->cy, cols - 1, vt->cy);
        else if (p0 == 1)
            erase(0, vt->cy, vt->cx, vt->cy);
        else
            erase(0, vt->cy, cols - 1, vt->cy);
        break;
    case 'L':
        if (vt->cy >= vt->top && vt->cy <= vt->bottom)
            scroll(vt->cy, vt->bottom, -clamp(n, 1, vt->bottom - vt->cy + 1));
        break;
    case 'M':
        if (vt->cy >= vt->top && vt->cy <= vt->bottom)
            scroll(vt->cy, vt->bottom, clamp(n, 1, vt->bottom - vt->cy + 1));
        break;
    case 'P':                           /* delete characters: the rest move left */
        n = clamp(n, 1, cols - vt->cx);
        for (int x = vt->cx; x < cols; x++)
            set(x, vt->cy, x + n < cols ? vt->grid[vt->cy * cols + x + n] : blank());
        break;
    case '@':                           /* insert blanks: the rest move right */
        n = clamp(n, 1, cols - vt->cx);
        for (int x = cols - 1; x >= vt->cx; x--)
            set(x, vt->cy, x - n >= vt->cx ? vt->grid[vt->cy * cols + x - n] : blank());
        break;
    case 'X':
        erase(vt->cx, vt->cy, clamp(vt->cx + n - 1, 0, cols - 1), vt->cy);
        break;
    case 'm':
        sgr();
        break;
    case 'r': {
        int t = (p0 ? p0 : 1) - 1, b = (vt->par[1] ? vt->par[1] : rows) - 1;
        if (t < b && b < rows) {
            vt->top = t;
            vt->bottom = b;
        } else {
            vt->top = 0;
            vt->bottom = rows - 1;
        }
        vt->cx = vt->cy = 0;
        break;
    }
    case 'n':                           /* status (5) and the cursor's place (6) */
        if (p0 == 5)
            ksnprintf(vt->reply, sizeof vt->reply, "\033[0n");
        else if (p0 == 6)
            ksnprintf(vt->reply, sizeof vt->reply, "\033[%d;%dR", vt->cy + 1, vt->cx + 1);
        break;
    case 's':
        vt->saved_x = vt->cx;
        vt->saved_y = vt->cy;
        break;
    case 'u':
        vt->cx = vt->saved_x;
        vt->cy = vt->saved_y;
        break;
    }
}

static void feed(unsigned c)
{
    switch (vt->state) {
    case S_TEXT:
        if (vt->utf_left) {
            if ((c & 0xC0) == 0x80) {
                if (--vt->utf_left == 0)
                    put_char(0);        /* (beyond ASCII: a box) */
                return;
            }
            vt->utf_left = 0;
        }
        if (c >= 0xC0 && c < 0xF8) {
            vt->utf_left = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            return;
        }
        if (c >= 32 && c < 127) {
            put_char(c);
            return;
        }
        switch (c) {
        case 8:
            vt->wrap_next = 0;
            if (vt->cx > 0)
                vt->cx--;
            break;
        case 9:
            vt->cx = clamp((vt->cx / 8 + 1) * 8, 0, cols - 1);
            break;
        case 10: case 11: case 12:
            vt->wrap_next = 0;
            line_feed();
            break;
        case 13:
            vt->wrap_next = 0;
            vt->cx = 0;
            break;
        case 27:
            vt->state = S_ESC;
            break;
        }
        return;
    case S_ESC:
        vt->state = S_TEXT;
        switch (c) {
        case '[':
            vt->state = S_CSI;
            memset(vt->par, 0, sizeof vt->par);
            vt->npar = vt->priv = 0;
            break;
        case ']':
            vt->state = S_OSC;
            break;
        case '7':
            vt->saved_x = vt->cx;
            vt->saved_y = vt->cy;
            vt->saved_fg = vt->fg;
            vt->saved_bg = vt->bg;
            vt->saved_bold = vt->bold;
            vt->saved_rev = vt->reverse;
            break;
        case '8':
            vt->cx = vt->saved_x;
            vt->cy = vt->saved_y;
            vt->fg = vt->saved_fg;
            vt->bg = vt->saved_bg;
            vt->bold = vt->saved_bold;
            vt->reverse = vt->saved_rev;
            update_attr();
            vt->wrap_next = 0;
            break;
        case 'c':
            reset();
            break;
        case 'D':
            line_feed();
            break;
        case 'E':
            vt->cx = 0;
            line_feed();
            break;
        case 'M':                       /* up a line, scrolling down at the top */
            if (vt->cy == vt->top)
                scroll(vt->top, vt->bottom, -1);
            else if (vt->cy > 0)
                vt->cy--;
            break;
        }
        return;
    case S_CSI:
        if (c >= '0' && c <= '9') {
            if (vt->par[vt->npar] < 10000)
                vt->par[vt->npar] = vt->par[vt->npar] * 10 + (int)(c - '0');
        } else if (c == ';') {
            if (vt->npar < 7)
                vt->npar++;
        } else if (c == '?' || c == '>' || c == '=') {
            vt->priv = 1;
        } else if (c >= 0x40 && c <= 0x7E) {
            vt->npar++;
            vt->state = S_TEXT;
            csi((int)c);
        } else if (c == 27) {
            vt->state = S_ESC;
        }
        return;
    case S_OSC:                         /* a title and such: up to BEL or ESC */
        if (c == 7)
            vt->state = S_TEXT;
        else if (c == 27)
            vt->state = S_ESC;
        return;
    }
}

/* a console's state, made when it is first written or shown */
static void vt_reset_state(struct vtstate *v)
{
    uint16_t *g = v->grid;
    memset(v, 0, sizeof *v);
    v->grid = g;
    v->fg = v->saved_fg = 7;
    v->attr = 0x07;
    v->show_cursor = 1;
    v->top = 0;
    v->bottom = rows - 1;
    for (int i = 0; i < rows * cols; i++)
        g[i] = (uint16_t)(' ' | 0x07 << 8);
}

static struct vtstate *vt_get(int n)
{
    if (mode == OFF || n < 1 || n > NCONS)
        return 0;
    if (!vts[n]) {
        struct vtstate *v = kmalloc(sizeof *v);
        uint16_t *g = v ? kmalloc((uint64_t)rows * cols * sizeof *g) : 0;
        if (!g) {
            if (v)
                kfree(v);
            return 0;
        }
        v->grid = g;
        vt_reset_state(v);
        vts[n] = v;
    }
    return vts[n];
}

static void redraw(void)
{
    for (int i = 0; i < rows * cols; i++)
        draw(i % cols, i / cols, 0);
    cursor(1);
}

void screen_vt_putc(int n, char c)
{
    struct vtstate *v = vt_get(n);
    if (!v)
        return;
    vt = v;
    cursor(0);
    feed((unsigned char)c);
    cursor(1);
    if (v->reply[0]) {
        char r[sizeof v->reply];
        memcpy(r, v->reply, sizeof r);
        v->reply[0] = 0;
        for (char *q = r; *q; q++)
            tty_screen_reply(n, *q);
    }
}

/* the screen shows console n: its text, unless a program draws there (it
   is told by its signal, VT_SETMODE, and draws again) */
void screen_show(int n)
{
    struct vtstate *v = vt_get(n);
    if (!v)
        return;
    shown = n;
    vt = v;
    if (!v->graphics)
        redraw();
}

int console_screen_present(void)
{
    return mode != OFF;
}

void screen_winsize(uint16_t ws[4])
{
    if (mode == OFF)
        return;
    ws[0] = (uint16_t)rows;
    ws[1] = (uint16_t)cols;
    ws[2] = (uint16_t)(mode == PIXELS ? width : 0);
    ws[3] = (uint16_t)(mode == PIXELS ? height : 0);
}

/* a pixel screen of that size: the cell size and the text's */
static void pixels(uint32_t w, uint32_t h, uint32_t p, uint32_t bpp)
{
    mode = PIXELS;
    width = w, height = h, pitch = p;
    bytespp = bpp / 8;
    scale = w >= 1920 ? 3 : w >= 960 ? 2 : 1;
    cellw = (FONT_W + 1) * scale;
    cellh = (FONT_H + 1) * scale;
    cols = (int)w / cellw;
    rows = (int)h / cellh;
    for (int i = 0; i < 16; i++)
        palette[i] = pack_rgb(rgb[i]);
    font_init();
}

static void clear(void)
{
    for (uint32_t y = 0; y < height; y++)
        for (uint32_t x = 0; x < width; x++)
            put_pixel(fb + (uint64_t)y * pitch + x * bytespp, palette[0]);
}

/* every console's text laid out again for cols x rows (from oc x orows):
   the top left kept, the cursor inside */
static void reflow(int oc, int orows)
{
    static uint16_t tmp[MAXROWS * MAXCOLS];
    for (int n = 0; n <= NCONS; n++) {
        struct vtstate *v = vts[n];
        if (!v)
            continue;
        for (int i = 0; i < rows * cols; i++)
            tmp[i] = 0x0700;
        for (int y = 0; y < rows && y < orows; y++)
            for (int x = 0; x < cols && x < oc; x++)
                tmp[y * cols + x] = v->grid[y * oc + x];
        memcpy(v->grid, tmp, sizeof(uint16_t) * (size_t)(rows * cols));
        if (v->cx >= cols)
            v->cx = cols - 1;
        if (v->cy >= rows)
            v->cy = rows - 1;
        v->top = 0;
        v->bottom = rows - 1;
    }
}

void screen_init(void)
{
    if (!boot.fb_addr)
        kprintf("rainyday: screen: none from the loader\n");
    else if (boot.fb_type == 2)
        kprintf("rainyday: screen: %ux%u text\n", boot.fb_width, boot.fb_height);
    else
        kprintf("rainyday: screen: %ux%u, %u bits a pixel\n",
                boot.fb_width, boot.fb_height, (unsigned)boot.fb_bpp);
    if (!boot.fb_addr || boot.fb_addr >= DIRECT_MAP_SIZE)
        return;
    pitch = boot.fb_pitch;
    if (boot.fb_type == 2) {            /* EGA text: a cell per character */
        mode = TEXT;
        cols = (int)boot.fb_width;
        rows = (int)boot.fb_height;
    } else if (boot.fb_type == 1 && (boot.fb_bpp == 32 || boot.fb_bpp == 24 || boot.fb_bpp == 16)) {
        if (boot.fb_addr + (uint64_t)pitch * boot.fb_height > DIRECT_MAP_SIZE)
            return;
        rpos = boot.fb_rpos, gpos = boot.fb_gpos, bpos = boot.fb_bpos;
        rsize = boot.fb_rsize, gsize = boot.fb_gsize, bsize = boot.fb_bsize;
        pixels(boot.fb_width, boot.fb_height, boot.fb_pitch, boot.fb_bpp);
    } else {
        return;
    }
    fb = P2V(boot.fb_addr);
    if (cols > MAXCOLS)
        cols = MAXCOLS;
    if (rows > MAXROWS)
        rows = MAXROWS;
    if (cols < 1 || rows < 2) {
        mode = OFF;
        return;
    }
    if (mode == PIXELS)                 /* what the loader left there */
        clear();
    vt = &vt1;
    vt_reset_state(&vt1);
    if (mode == TEXT)
        for (int i = 0; i < rows * cols; i++)
            draw(i % cols, i / cols, 0);
    cursor(1);
    screen_winsize(console_tty.winsize);
}

int screen_active(void)
{
    return mode != OFF;
}

void screen_gated(uint64_t pa, uint64_t len)
{
    if (mode != PIXELS || !boot.fb_addr || boot.fb_addr < pa || boot.fb_addr >= pa + len)
        return;
    mode = OFF;                         /* (nothing draws once mode is OFF: on_screen's callers check it) */
    fb = 0;
    kprintf("rainyday: screen: its memory went to the device gate (%#lx): the console is the serial line's now\n",
            (unsigned long)boot.fb_addr);
}

/* that device back from the gate (its driver gave up, or was never
   started): the loader's screen again, if it was the one taken and the
   console is on no driver's buffer meanwhile. A driver that set a mode
   may have left it showing something else: the text goes there anyway
   (the serial line has it too). */
void screen_ungated(uint64_t pa, uint64_t len)
{
    if (mode != OFF || attached || !boot.fb_addr || boot.fb_addr < pa || boot.fb_addr >= pa + len ||
        boot.fb_type != 1 || boot.fb_addr + (uint64_t)boot.fb_pitch * boot.fb_height > DIRECT_MAP_SIZE)
        return;
    int oc = cols, orows = rows;
    rpos = boot.fb_rpos, gpos = boot.fb_gpos, bpos = boot.fb_bpos;
    rsize = boot.fb_rsize, gsize = boot.fb_gsize, bsize = boot.fb_bsize;
    pixels(boot.fb_width, boot.fb_height, boot.fb_pitch, boot.fb_bpp);
    if (cols > MAXCOLS)
        cols = MAXCOLS;
    if (rows > MAXROWS)
        rows = MAXROWS;
    if (cols < 1 || rows < 2) {
        mode = OFF;
        return;
    }
    if (oc > 0 && orows > 0 && (oc != cols || orows != rows))
        reflow(oc, orows);
    fb = P2V(boot.fb_addr);
    clear();
    if (vts[shown] && !vts[shown]->graphics) {
        vt = vts[shown];
        redraw();
    }
    cursor(1);
    screen_winsize(console_tty.winsize);
    kprintf("rainyday: screen: back from the device gate (%#lx): the console is on it again\n",
            (unsigned long)boot.fb_addr);
}

/* the console on a display driver's buffer (dev/dri.c, DRIHOST_CONSOLE):
   the screen the gate took comes back on the driver's console buffer (its
   VRAM: what the card shows while no program sets a mode), 32 bits a
   pixel, x8r8g8b8. Only when the screen is off (taken, or none). */
int screen_attach(uint64_t pa, uint32_t w, uint32_t h, uint32_t p, uint32_t bpp)
{
    if (mode != OFF || bpp != 32 || w < 64 || h < 64 || w > 16384 || h > 16384 || p < w * 4)
        return -1;
    /* ioremap's space is never given back: a driver restarting (its
       console attached again each time) used it up, and the next device
       had none (the second audit's low list). The last mapping kept, used
       again when the buffer lies within it */
    static uint64_t map_pa, map_len;
    static uint8_t *map_va;
    uint64_t len = (uint64_t)p * h;
    uint8_t *va;
    if (map_va && pa >= map_pa && pa - map_pa <= map_len && len <= map_len - (pa - map_pa)) {
        va = map_va + (pa - map_pa);
    } else {
        if (!(va = ioremap(pa, len)))
            return -1;
        map_pa = pa;
        map_len = len;
        map_va = va;
    }
    return screen_attach_va(va, pa, w, h, p, bpp);
}

/* the same at va (mapped by the caller: a driver's buffer in memory, a
   memfd's pages), known as id (screen_detach's) */
int screen_attach_va(void *va, uint64_t pa, uint32_t w, uint32_t h, uint32_t p, uint32_t bpp)
{
    if (mode != OFF || bpp != 32 || w < 64 || h < 64 || w > 16384 || h > 16384 || p < w * 4 || !pa)
        return -1;
    int oc = cols, orows = rows;
    fb = va;
    rpos = 16, gpos = 8, bpos = 0, rsize = gsize = bsize = 8;
    pixels(w, h, p, bpp);
    if (cols > MAXCOLS)
        cols = MAXCOLS;
    if (rows > MAXROWS)
        rows = MAXROWS;
    if (cols < 1 || rows < 2) {
        mode = OFF;
        fb = 0;
        return -1;
    }
    if (oc > 0 && orows > 0 && (oc != cols || orows != rows))
        reflow(oc, orows);
    attached = pa;
    clear();
    if (vts[shown] && !vts[shown]->graphics) {
        vt = vts[shown];
        redraw();
    }
    cursor(1);
    screen_winsize(console_tty.winsize);
    kprintf("rainyday: screen: on the display driver's buffer (%#lx, %ux%u): the console is back\n",
            (unsigned long)pa, w, h);
    return 0;
}

/* drawn on since last asked (a driver whose buffer is memory shows it
   when told: DRIHOST_DRAWN) */
int screen_drawn(void)
{
    int d = drawn;
    drawn = 0;
    return d;
}

/* that driver went (its server closed /dev/dri-host): the screen is off again */
void screen_detach(uint64_t pa)
{
    if (mode != PIXELS || !attached || attached != pa)
        return;
    mode = OFF;
    fb = 0;
    attached = 0;
    kprintf("rainyday: screen: its display driver went: the console is the serial line's\n");
}

/* KDSETMODE on console n: KD_GRAPHICS (1) leaves the screen to a program
   while it shows n; KD_TEXT (0) takes it back and draws the text again */
void screen_set_graphics(int n, int on)
{
    struct vtstate *v = vt_get(n);
    if (!v || v->graphics == !!on)
        return;
    v->graphics = !!on;
    if (!on && n == shown) {
        vt = v;
        redraw();
    }
}

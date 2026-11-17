/* Nilix x86-64: the console on the screen. The loader leaves either a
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

#define MAXCOLS 256
#define MAXROWS 128

enum { OFF, PIXELS, TEXT };
static int mode;
static uint8_t *fb;
static uint32_t pitch, bytespp;
static int scale, cellw, cellh;
static int cols, rows;
static uint32_t palette[16];

/* a cell: the character (0: one the font lacks) and its colours, the
   foreground (ANSI order, 8+ bright) in bits 8..11, the background above */
static uint16_t grid[MAXROWS * MAXCOLS];

static int cx, cy;                      /* the cursor */
static int wrap_next;                   /* the last column was written: wrap before the next */
static int top, bottom;                 /* the scrolling region, inclusive */
static int fg = 7, bg, bold, reverse;
static uint8_t attr = 0x07;
static int show_cursor = 1;
static int graphics;                    /* KD_GRAPHICS: a program draws (/dev/fb0); the grid is kept, not drawn */
static int saved_x, saved_y, saved_fg = 7, saved_bg, saved_bold, saved_rev;

enum { S_TEXT, S_ESC, S_CSI, S_OSC };
static int state;
static int par[8], npar, priv;
static int utf_left;                    /* continuation bytes still to come */
static char reply[24];                  /* an answer to a query, typed in after the output */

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
    return (r >> (8 - boot.fb_rsize)) << boot.fb_rpos |
           (g >> (8 - boot.fb_gsize)) << boot.fb_gpos |
           (b >> (8 - boot.fb_bsize)) << boot.fb_bpos;
}

static void put_pixel(uint8_t *p, uint32_t v)
{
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
    if (graphics)
        return;
    uint16_t v = grid[y * cols + x];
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
    if (grid[y * cols + x] != v) {
        grid[y * cols + x] = v;
        draw(x, y, 0);
    }
}

static uint16_t blank(void)
{
    return (uint16_t)(' ' | (7 | (attr & 0xF0)) << 8);
}

static void cursor(int on)
{
    if (graphics)
        return;
    if (mode == TEXT) {
        uint16_t pos = (uint16_t)(cy * cols + cx);
        outb(0x3D4, 0x0F);
        outb(0x3D5, (uint8_t)pos);
        outb(0x3D4, 0x0E);
        outb(0x3D5, (uint8_t)(pos >> 8));
    } else if (show_cursor || !on) {
        draw(cx, cy, on);
    }
}

/* lines t..b move up (n > 0) or down by |n|; the ones left are cleared */
static void scroll(int t, int b, int n)
{
    uint16_t e = blank();
    if (n > 0) {
        for (int y = t; y <= b; y++)
            for (int x = 0; x < cols; x++)
                set(x, y, y + n <= b ? grid[(y + n) * cols + x] : e);
    } else {
        n = -n;
        for (int y = b; y >= t; y--)
            for (int x = 0; x < cols; x++)
                set(x, y, y - n >= t ? grid[(y - n) * cols + x] : e);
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
    if (cy == bottom)
        scroll(top, bottom, 1);
    else if (cy < rows - 1)
        cy++;
}

static void put_char(unsigned ch)
{
    if (wrap_next) {
        wrap_next = 0;
        cx = 0;
        line_feed();
    }
    set(cx, cy, (uint16_t)(ch | attr << 8));
    if (cx == cols - 1)
        wrap_next = 1;
    else
        cx++;
}

static void update_attr(void)
{
    int f = fg + (bold && fg < 8 ? 8 : 0), b = bg;
    if (reverse) {
        int t = f;
        f = b;
        b = t;
    }
    attr = (uint8_t)(f | b << 4);
}

static void sgr(void)
{
    for (int i = 0; i < npar; i++) {
        int v = par[i];
        if (v == 0) {
            fg = 7;
            bg = bold = reverse = 0;
        } else if (v == 1) {
            bold = 1;
        } else if (v == 22) {
            bold = 0;
        } else if (v == 7) {
            reverse = 1;
        } else if (v == 27) {
            reverse = 0;
        } else if (v >= 30 && v <= 37) {
            fg = v - 30;
        } else if (v == 39) {
            fg = 7;
        } else if (v >= 40 && v <= 47) {
            bg = v - 40;
        } else if (v == 49) {
            bg = 0;
        } else if (v >= 90 && v <= 97) {
            fg = v - 90 + 8;
        } else if (v >= 100 && v <= 107) {
            bg = v - 100 + 8;
        } else if (v == 38 || v == 48) {        /* 5;n (the first 16 kept) or 2;r;g;b */
            if (i + 2 < npar && par[i + 1] == 5) {
                if (par[i + 2] < 16)
                    *(v == 38 ? &fg : &bg) = par[i + 2];
                i += 2;
            } else if (i + 1 < npar && par[i + 1] == 2) {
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
    fg = 7;
    bg = bold = reverse = 0;
    update_attr();
    top = 0;
    bottom = rows - 1;
    show_cursor = 1;
    cx = cy = wrap_next = 0;
    erase(0, 0, cols - 1, rows - 1);
}

static void csi(int c)
{
    int p0 = par[0], n = p0 ? p0 : 1;
    if (priv) {                         /* ?25h / ?25l: the cursor; the rest are ignored */
        if ((c == 'h' || c == 'l') && p0 == 25)
            show_cursor = c == 'h';
        return;
    }
    if (c != 'm')
        wrap_next = 0;
    switch (c) {
    case 'A': cy = clamp(cy - n, 0, rows - 1); break;
    case 'B': case 'e': cy = clamp(cy + n, 0, rows - 1); break;
    case 'C': case 'a': cx = clamp(cx + n, 0, cols - 1); break;
    case 'D': cx = clamp(cx - n, 0, cols - 1); break;
    case 'E': cx = 0; cy = clamp(cy + n, 0, rows - 1); break;
    case 'F': cx = 0; cy = clamp(cy - n, 0, rows - 1); break;
    case 'G': case '`': cx = clamp(n - 1, 0, cols - 1); break;
    case 'd': cy = clamp(n - 1, 0, rows - 1); break;
    case 'H': case 'f':
        cy = clamp((p0 ? p0 : 1) - 1, 0, rows - 1);
        cx = clamp((par[1] ? par[1] : 1) - 1, 0, cols - 1);
        break;
    case 'J':
        if (p0 == 0)
            erase(cx, cy, cols - 1, rows - 1);
        else if (p0 == 1)
            erase(0, 0, cx, cy);
        else
            erase(0, 0, cols - 1, rows - 1);
        break;
    case 'K':
        if (p0 == 0)
            erase(cx, cy, cols - 1, cy);
        else if (p0 == 1)
            erase(0, cy, cx, cy);
        else
            erase(0, cy, cols - 1, cy);
        break;
    case 'L':
        if (cy >= top && cy <= bottom)
            scroll(cy, bottom, -clamp(n, 1, bottom - cy + 1));
        break;
    case 'M':
        if (cy >= top && cy <= bottom)
            scroll(cy, bottom, clamp(n, 1, bottom - cy + 1));
        break;
    case 'P':                           /* delete characters: the rest move left */
        n = clamp(n, 1, cols - cx);
        for (int x = cx; x < cols; x++)
            set(x, cy, x + n < cols ? grid[cy * cols + x + n] : blank());
        break;
    case '@':                           /* insert blanks: the rest move right */
        n = clamp(n, 1, cols - cx);
        for (int x = cols - 1; x >= cx; x--)
            set(x, cy, x - n >= cx ? grid[cy * cols + x - n] : blank());
        break;
    case 'X':
        erase(cx, cy, clamp(cx + n - 1, 0, cols - 1), cy);
        break;
    case 'm':
        sgr();
        break;
    case 'r': {
        int t = (p0 ? p0 : 1) - 1, b = (par[1] ? par[1] : rows) - 1;
        if (t < b && b < rows) {
            top = t;
            bottom = b;
        } else {
            top = 0;
            bottom = rows - 1;
        }
        cx = cy = 0;
        break;
    }
    case 'n':                           /* status (5) and the cursor's place (6) */
        if (p0 == 5)
            ksnprintf(reply, sizeof reply, "\033[0n");
        else if (p0 == 6)
            ksnprintf(reply, sizeof reply, "\033[%d;%dR", cy + 1, cx + 1);
        break;
    case 's':
        saved_x = cx;
        saved_y = cy;
        break;
    case 'u':
        cx = saved_x;
        cy = saved_y;
        break;
    }
}

static void feed(unsigned c)
{
    switch (state) {
    case S_TEXT:
        if (utf_left) {
            if ((c & 0xC0) == 0x80) {
                if (--utf_left == 0)
                    put_char(0);        /* (beyond ASCII: a box) */
                return;
            }
            utf_left = 0;
        }
        if (c >= 0xC0 && c < 0xF8) {
            utf_left = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            return;
        }
        if (c >= 32 && c < 127) {
            put_char(c);
            return;
        }
        switch (c) {
        case 8:
            wrap_next = 0;
            if (cx > 0)
                cx--;
            break;
        case 9:
            cx = clamp((cx / 8 + 1) * 8, 0, cols - 1);
            break;
        case 10: case 11: case 12:
            wrap_next = 0;
            line_feed();
            break;
        case 13:
            wrap_next = 0;
            cx = 0;
            break;
        case 27:
            state = S_ESC;
            break;
        }
        return;
    case S_ESC:
        state = S_TEXT;
        switch (c) {
        case '[':
            state = S_CSI;
            memset(par, 0, sizeof par);
            npar = priv = 0;
            break;
        case ']':
            state = S_OSC;
            break;
        case '7':
            saved_x = cx;
            saved_y = cy;
            saved_fg = fg;
            saved_bg = bg;
            saved_bold = bold;
            saved_rev = reverse;
            break;
        case '8':
            cx = saved_x;
            cy = saved_y;
            fg = saved_fg;
            bg = saved_bg;
            bold = saved_bold;
            reverse = saved_rev;
            update_attr();
            wrap_next = 0;
            break;
        case 'c':
            reset();
            break;
        case 'D':
            line_feed();
            break;
        case 'E':
            cx = 0;
            line_feed();
            break;
        case 'M':                       /* up a line, scrolling down at the top */
            if (cy == top)
                scroll(top, bottom, -1);
            else if (cy > 0)
                cy--;
            break;
        }
        return;
    case S_CSI:
        if (c >= '0' && c <= '9') {
            if (par[npar] < 10000)
                par[npar] = par[npar] * 10 + (int)(c - '0');
        } else if (c == ';') {
            if (npar < 7)
                npar++;
        } else if (c == '?' || c == '>' || c == '=') {
            priv = 1;
        } else if (c >= 0x40 && c <= 0x7E) {
            npar++;
            state = S_TEXT;
            csi((int)c);
        } else if (c == 27) {
            state = S_ESC;
        }
        return;
    case S_OSC:                         /* a title and such: up to BEL or ESC */
        if (c == 7)
            state = S_TEXT;
        else if (c == 27)
            state = S_ESC;
        return;
    }
}

void screen_putc(char c)
{
    if (mode == OFF)
        return;
    cursor(0);
    feed((unsigned char)c);
    cursor(1);
    if (reply[0]) {
        char r[sizeof reply];
        memcpy(r, reply, sizeof r);
        reply[0] = 0;
        for (char *q = r; *q; q++)
            tty_input(&console_tty, *q);
    }
}

void screen_init(void)
{
    if (!boot.fb_addr)
        kprintf("nilix: screen: none from the loader\n");
    else if (boot.fb_type == 2)
        kprintf("nilix: screen: %ux%u text\n", boot.fb_width, boot.fb_height);
    else
        kprintf("nilix: screen: %ux%u, %u bits a pixel, from the loader\n",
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
        mode = PIXELS;
        bytespp = boot.fb_bpp / 8;
        scale = boot.fb_width >= 1920 ? 3 : boot.fb_width >= 960 ? 2 : 1;
        cellw = (FONT_W + 1) * scale;
        cellh = (FONT_H + 1) * scale;
        cols = (int)boot.fb_width / cellw;
        rows = (int)boot.fb_height / cellh;
        for (int i = 0; i < 16; i++)
            palette[i] = pack_rgb(rgb[i]);
        font_init();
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
        for (uint32_t y = 0; y < boot.fb_height; y++)
            for (uint32_t x = 0; x < boot.fb_width; x++)
                put_pixel(fb + (uint64_t)y * pitch + x * bytespp, palette[0]);
    for (int i = 0; i < rows * cols; i++)
        grid[i] = (uint16_t)(' ' | 0x07 << 8);
    if (mode == TEXT)
        for (int i = 0; i < rows * cols; i++)
            draw(i % cols, i / cols, 0);
    top = 0;
    bottom = rows - 1;
    cursor(1);
    console_tty.winsize[0] = (uint16_t)rows;
    console_tty.winsize[1] = (uint16_t)cols;
    console_tty.winsize[2] = (uint16_t)(mode == PIXELS ? boot.fb_width : 0);
    console_tty.winsize[3] = (uint16_t)(mode == PIXELS ? boot.fb_height : 0);
}

int screen_active(void)
{
    return mode != OFF;
}

/* KDSETMODE: KD_GRAPHICS (1) leaves the screen to a program; KD_TEXT (0)
   takes it back and draws the text again */
void screen_set_graphics(int on)
{
    if (mode == OFF || graphics == !!on)
        return;
    graphics = !!on;
    if (!graphics) {
        for (int i = 0; i < rows * cols; i++)
            draw(i % cols, i / cols, 0);
        cursor(1);
    }
}

int screen_graphics(void)
{
    return graphics;
}

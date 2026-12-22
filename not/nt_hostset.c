/* NOT: the host desktop's look (ticket 0117: NOT follows the host's settings): its colour scheme (light or dark), its
   accent colour and its DPI, as the display helper reads them (XSETTINGS, Xft.dpi, the desktop portal's
   org.freedesktop.appearance) and tells NOT (BKM_SETTINGS, at start and on each change): lines "key=value":
     scheme=light|dark   accent=RRGGBB (hex, as CSS)   dpi=N (96 = 100%)
   A key not told keeps its value. The system colours: the classic scheme for light, a dark one for dark, the accent
   on the selection, the active caption and the menu's highlight; applied live (WM_SYSCOLORCHANGE, repainted). The
   DPI: LOGPIXELSX/Y (GetDeviceCaps) and gpsi->dmLogPixels: programs size their fonts by it (as Windows' "large
   fonts"); NOT's own metrics (captions, frames, scroll bars, menus, icons) and its UI fonts scale with
   it too (the owner, 12-22): nothing changes at 96 dpi. No ReactOS tool (desk.cpl) runs for any of it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "not.h"
#include "w32k.h"
#include "w32k_layout.h"

int host_dpi = 96;

/* COLOR_SCROLLBAR .. COLOR_MENUBAR, 0x00BBGGRR */
static const uint32_t light[31] = {
    0xC8D0D4, 0x985A3A, 0x6A240A, 0x808080, 0xC8D0D4, 0xFFFFFF, 0x000000, 0x000000,
    0x000000, 0xFFFFFF, 0xC8D0D4, 0xC8D0D4, 0x808080, 0x6A240A, 0xFFFFFF, 0xC8D0D4,
    0x808080, 0x808080, 0x000000, 0xC8D0D4, 0xFFFFFF, 0x404040, 0xC8D0D4, 0x000000,
    0xE1FFFF, 0xB5B5B5, 0x800000, 0xF0CAA6, 0xC0C0C0, 0xC8D0D4, 0xC8D0D4,
};
static const uint32_t dark[31] = {
    0x2B2B2B, 0x202020, 0xD77800, 0x3C3C3C, 0x2B2B2B, 0x1E1E1E, 0x000000, 0xF0F0F0,
    0xF0F0F0, 0xFFFFFF, 0x3C3C3C, 0x2B2B2B, 0x252525, 0xD77800, 0xFFFFFF, 0x333333,
    0x1A1A1A, 0x8C8C8C, 0xF0F0F0, 0xB4B4B4, 0x5A5A5A, 0x000000, 0x464646, 0xF0F0F0,
    0x3A3A3A, 0xB5B5B5, 0xFFA54C, 0xD77800, 0x3C3C3C, 0xD77800, 0x2B2B2B,
};

static int scheme_dark = -1;            /* (-1: not told: NOT's defaults left alone) */
static int32_t accent = -1;             /* COLORREF; -1: the scheme's own */

static int bright(uint32_t c)           /* (light enough for black text on it) */
{
    return 299 * (c & 0xFF) + 587 * (c >> 8 & 0xFF) + 114 * (c >> 16 & 0xFF) > 150000;
}

static void colours_apply(void)
{
    if (scheme_dark < 0 && accent < 0) {
        win_syscolors_changed();        /* (a DPI change alone: repainted) */
        return;
    }
    uint32_t rgb[31];
    int idx[31];
    memcpy(rgb, scheme_dark > 0 ? dark : light, sizeof rgb);
    if (accent >= 0) {
        uint32_t a = (uint32_t)accent, txt = bright(a) ? 0x000000 : 0xFFFFFF;
        static const int on[] = { 2, 13, 27, 29 };     /* ACTIVECAPTION, HIGHLIGHT, GRADIENTACTIVECAPTION, MENUHILIGHT */
        for (size_t i = 0; i < sizeof on / sizeof on[0]; i++)
            rgb[on[i]] = a;
        rgb[14] = txt;                  /* HIGHLIGHTTEXT */
        rgb[9] = txt;                   /* CAPTIONTEXT */
        rgb[26] = a;                    /* HOTLIGHT */
    }
    for (int i = 0; i < 31; i++)
        idx[i] = i;
    syscolors_set(31, idx, rgb);
    win_syscolors_changed();
}

void host_settings(const char *body, size_t len)
{
    char line[256];
    int colours = 0;
    for (size_t at = 0; at < len;) {
        size_t n = 0;
        while (at < len && body[at] != '\n') {
            if (n + 1 < sizeof line)
                line[n++] = body[at];
            at++;
        }
        at++;
        line[n] = 0;
        char *v = strchr(line, '=');
        if (!v)
            continue;
        *v++ = 0;
        if (!strcmp(line, "scheme")) {
            int d = !strcmp(v, "dark") ? 1 : !strcmp(v, "light") ? 0 : -1;
            if (d != scheme_dark)
                scheme_dark = d, colours = 1;
        } else if (!strcmp(line, "accent")) {
            int32_t a = -1;
            if (strlen(v) == 6 && strspn(v, "0123456789abcdefABCDEF") == 6) {
                uint32_t x = (uint32_t)strtoul(v, 0, 16);
                a = (int32_t)((x >> 16 & 0xFF) | (x & 0xFF00) | (x & 0xFF) << 16);    /* (RRGGBB to 0x00BBGGRR) */
            }
            if (a != accent)
                accent = a, colours = 1;
        } else if (!strcmp(line, "dpi")) {
            int d = atoi(v);
            if (d >= 48 && d <= 480 && d != host_dpi) {
                host_dpi = d;
                metrics_dpi();          /* (NOT's own metrics too, and dmLogPixels: the owner, 12-22) */
                colours = 1;            /* (everything repainted at the new sizes) */
            }
        }
    }
    if (verbose)
        fprintf(stderr, "not: the host's look: scheme %s, accent %#x, dpi %d\n",
                scheme_dark < 0 ? "untold" : scheme_dark ? "dark" : "light", (unsigned)accent, host_dpi);
    if (colours)
        colours_apply();
}

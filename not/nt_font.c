/* NOT's win32k (ticket 0084, M4): fonts. The faces are ReactOS's own
   TrueType files (NOT_ROOT/c/ReactOS/Fonts), read when first asked for;
   stb_truetype (not/stb_truetype.h, MIT) draws them, grey-scale
   antialiased, without hinting.

   A logical font (what CreateFont asks: height, weight, italic, face
   name) is realised as a face at a pixel size: font_realize, kept and
   shared. Its metrics as GDI gives them (TEXTMETRIC: from the face's OS/2
   table's Windows ascent and descent, as Windows does for TrueType), each
   character's advance (whole pixels, as GDI's), and its glyph: coverage,
   0..255, placed from the pen on the baseline.

   Heights as LOGFONT's: < 0, the character height (the em) in pixels; > 0,
   the cell height (ascent + descent); 0, the default (a 16-pixel cell).
   Faces by name, through a short table of what ReactOS and programs ask
   for (MS Shell Dlg, MS Sans Serif, System: Tahoma); weight >= 600 takes
   the bold file, italic the italic one, where the face has them; an
   unknown name: Tahoma (fixed pitch asked: Courier New).

   The font files above are the system's. A program's own fonts (AddFontResource, AddFontMemResourceEx:
   ticket 0103) are parsed and drawn by a sealed helper (nt_fontd.c): NOT keeps their bytes (GetFontData)
   and what the helper said of them, checked. They come first for their family names: everyone's (public)
   and the asking process's own (FR_PRIVATE, memory fonts); a process's own go with it. */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#include "nt_font.h"

/* ---- faces: the files ---- */

struct face {
    const char *file;                   /* in ReactOS/Fonts */
    int tried;
    unsigned char *data;
    size_t len;                         /* (the file's: GetFontData's whole) */
    stbtt_fontinfo info;
    int em, win_ascent, win_descent, line_gap, avg_width, max_width;
};

/* a family: its four files (regular, bold, italic, bold italic; 0: none) */
#define FF_ROMAN 0x10
#define FF_SWISS 0x20
#define FF_MODERN 0x30
#define FF_SCRIPT 0x40
#define FF_DECORATIVE 0x50
static const struct family {
    const char *names;                  /* '|'-separated, what programs ask for */
    const char *file[4];
    int fixed;
    int ff;                             /* (TEXTMETRIC's family: FF_*) */
    int symbol;                         /* (SYMBOL_CHARSET's) */
    int like;                           /* the family drawing it when its files are not there (-1: the system's) */
} families[] = {
    { "Tahoma|MS Shell Dlg|MS Shell Dlg 2|MS Sans Serif|System|Microsoft Sans Serif|Segoe UI",
      { "tahoma.ttf", "tahomabd.ttf", 0, 0 }, 0, FF_SWISS, 0, -1 },
    { "Arial|Helvetica", { "arial.ttf", "arialbd.ttf", "ariali.ttf", "arialbi.ttf" }, 0, FF_SWISS, 0, -1 },
    { "Courier New|Courier|Fixedsys|Terminal|Consolas",
      { "cour.ttf", "courbd.ttf", "couri.ttf", "courbi.ttf" }, 1, FF_MODERN, 0, -1 },
    { "Times New Roman|Times|MS Serif", { "times.ttf", "timesbd.ttf", "timesi.ttf", "timesbi.ttf" }, 0, FF_ROMAN, 0, -1 },
    { "Marlett", { "Marlett.ttf", 0, 0, 0 }, 0, FF_DECORATIVE, 1, -1 },
    { "Symbol", { "symbol.ttf", 0, 0, 0 }, 0, FF_DECORATIVE, 1, -1 },
    /* NOT's own face (owner, 12-08: a dyslexia-friendly one by default): what the system's faces (the first
       family's names, and unknown ones) are drawn with when it is there. NOT_UI_FONT=none: ReactOS's Tahoma */
    { "OpenDyslexic", { "OpenDyslexic-Regular.otf", "OpenDyslexic-Bold.otf", "OpenDyslexic-Italic.otf",
                        "OpenDyslexic-Bold-Italic.otf" }, 0, FF_SWISS, 0, -1 },
    /* ReactOS's other faces (each drawn by a like one when not there) */
    { "Georgia", { "georgia.ttf", "georgiab.ttf", "georgiai.ttf", "georgiaz.ttf" }, 0, FF_ROMAN, 0, 3 },
    { "Palatino Linotype|Book Antiqua|Palatino", { "pala.ttf", "palab.ttf", "palai.ttf", "palabi.ttf" }, 0,
      FF_ROMAN, 0, 3 },
    { "Verdana", { "verdana.ttf", "verdanab.ttf", "verdanai.ttf", "verdanaz.ttf" }, 0, FF_SWISS, 0, 1 },
    { "Trebuchet MS", { "trebuc.ttf", "trebucbd.ttf", "trebucit.ttf", "trebucbi.ttf" }, 0, FF_SWISS, 0, 1 },
    { "Arial Black", { "ariblk.ttf", 0, 0, 0 }, 0, FF_SWISS, 0, 1 },
    { "Franklin Gothic Medium", { "framd.ttf", 0, "framdit.ttf", 0 }, 0, FF_SWISS, 0, 1 },
    { "Comic Sans MS", { "comic.ttf", "comicbd.ttf", 0, 0 }, 0, FF_SCRIPT, 0, 1 },
    { "Lucida Console", { "lucon.ttf", 0, 0, 0 }, 1, FF_MODERN, 0, 2 },
    { "Wingdings", { "wingding.ttf", 0, 0, 0 }, 0, FF_DECORATIVE, 1, -1 },
    { "FreeSans", { "FreeSans.ttf", "FreeSansBold.ttf", "FreeSansOblique.ttf", "FreeSansBoldOblique.ttf" }, 0,
      FF_SWISS, 0, 1 },
};
#define UI_FAM 6
#define NFAM (sizeof families / sizeof families[0])
static struct face faces[NFAM][4];

static unsigned short be16(const unsigned char *p) { return (unsigned short)(p[0] << 8 | p[1]); }

/* a file of ReactOS/Fonts, its name's case aside: mapped; 0: none */
static unsigned char *map_font(const char *name, size_t *len)
{
    const char *r = getenv("NOT_ROOT");
    char dir[512], path[800];
    snprintf(dir, sizeof dir, "%s/c/ReactOS/Fonts", r ? r : "/usr/lib/not");
    DIR *d = opendir(dir);
    struct dirent *e;
    int fd = -1;
    while (d && (e = readdir(d)))
        if (!strcasecmp(e->d_name, name)) {
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
            fd = open(path, O_RDONLY | O_CLOEXEC);
            break;
        }
    if (d)
        closedir(d);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || st.st_size < 12) {
        if (fd >= 0)
            close(fd);
        return 0;
    }
    void *p = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED)
        return 0;
    *len = (size_t)st.st_size;
    return p;
}

static struct face *face_load(int fam, int style)
{
    struct face *f = &faces[fam][style];
    if (f->tried)
        return f->data ? f : 0;
    f->tried = 1;
    f->file = families[fam].file[style];
    size_t len;
    if (!f->file || !(f->data = map_font(f->file, &len)))
        return 0;
    f->len = len;
    if (!stbtt_InitFont(&f->info, f->data, stbtt_GetFontOffsetForIndex(f->data, 0))) {
        fprintf(stderr, "not: font %s: not one stb_truetype reads\n", f->file);
        munmap(f->data, len);
        f->data = 0;
        return 0;
    }
    f->em = be16(f->data + f->info.head + 18);
    int asc, desc, gap, x0, y0, x1, y1;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    stbtt_GetFontBoundingBox(&f->info, &x0, &y0, &x1, &y1);
    f->win_ascent = asc, f->win_descent = -desc, f->line_gap = gap;
    f->max_width = x1 - x0;
    f->avg_width = f->em / 2;
    unsigned os2 = stbtt__find_table(f->data, (unsigned)f->info.fontstart, "OS/2");
    if (os2) {                          /* (Windows' own: usWinAscent, usWinDescent, xAvgCharWidth) */
        f->avg_width = (short)be16(f->data + os2 + 2);
        f->win_ascent = be16(f->data + os2 + 74);
        f->win_descent = be16(f->data + os2 + 76);
        int hhea_total = asc - desc + gap;
        f->line_gap = hhea_total - (f->win_ascent + f->win_descent);
        if (f->line_gap < 0)
            f->line_gap = 0;
    }
    if (f->em <= 0 || f->win_ascent + f->win_descent <= 0) {
        munmap(f->data, len);
        f->data = 0;
        return 0;
    }
    return f;
}

/* the family a face name asks for (UTF-16, n characters); -1: none known */
static int family_of(const uint16_t *name, int fixed)
{
    char a[64];
    int n = 0;
    for (; n < 63 && name[n]; n++)
        a[n] = name[n] < 128 ? (char)name[n] : '?';
    a[n] = 0;
    for (size_t i = 0; n && i < NFAM; i++) {
        const char *p = families[i].names;
        while (*p) {
            const char *bar = strchr(p, '|');
            size_t l = bar ? (size_t)(bar - p) : strlen(p);
            if (l == (size_t)n && !strncasecmp(p, a, l))
                return (int)i;
            p += l + (bar ? 1 : 0);
        }
    }
    return fixed ? 2 : 0;
}

/* ---- realised fonts ---- */

struct glyph {
    uint32_t ch;
    int advance, w, h, x, y;            /* the bitmap's place from the pen: x right, y down from the baseline */
    uint8_t *bits;
    struct glyph *next;
};

/* ---- fonts added at run time ---- */

struct added {
    struct face face;                   /* (its metrics as the helper gave them; data, len: NOT's copy) */
    struct fontd_info info;
    int id;                             /* (the helper's) */
    unsigned gen;
    char path[4096];                    /* its file ("": from memory) */
    uint64_t mem;                       /* AddFontMemResourceEx's handle (0: from a file) */
    int pid;                            /* 0: everyone's; else the process's own */
    int refs;                           /* (added this many times: removed as often) */
    struct added *next;
};
static struct added *addeds;
static uint64_t next_mem = 1;

static int ascii_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int name_eq(const uint16_t *a, const uint16_t *b)    /* (case aside, ASCII's) */
{
    for (int i = 0; i < 32; i++) {
        if (ascii_lower(a[i]) != ascii_lower(b[i]))
            return 0;
        if (!a[i])
            return 1;
    }
    return 1;
}

static int seen_by(const struct added *a, int pid)
{
    return (!a->pid || a->pid == pid) && fontd_alive(a->gen);
}

static int added_bold(const struct added *a) { return a->info.bold || a->info.weight >= 600; }

/* the added face for a logical font: its family name's, the style nearest */
static struct added *added_for(const struct logfont *lf, int pid)
{
    struct added *best = 0;
    int bs = -1, bold = lf->weight >= 600, italic = lf->italic != 0;
    for (struct added *a = addeds; a; a = a->next) {
        if (!seen_by(a, pid) || !name_eq(a->info.family, lf->face))
            continue;
        int sc = (added_bold(a) == bold) * 2 + ((a->info.italic != 0) == italic) + (a->pid ? 4 : 0);
        if (sc > bs)
            bs = sc, best = a;
    }
    return best;
}

static int ff_of_class(int c)           /* (OS/2 sFamilyClass to TEXTMETRIC's family) */
{
    return c >= 1 && c <= 7 ? FF_ROMAN : c == 8 ? FF_SWISS : c == 10 ? FF_SCRIPT : c == 12 ? FF_DECORATIVE : 0;
}

struct font {
    struct logfont lf;
    int fam, style;
    struct face *face;
    struct added *add;                  /* (an added face's: drawn by the helper) */
    float scale;
    struct textmetric tm;
    int underline_pos, underline_size;  /* below the baseline, thickness */
    struct glyph *hash[256];
    struct font *next;
};
static struct font *fonts;

static int iround(float v) { return v < 0 ? -(int)(-v + 0.5f) : (int)(v + 0.5f); }

/* family i's first name, if its regular face is there (1; *fixed its pitch); 0: not there; -1: no such family */
static void ascii_name(const uint16_t *w, char *out, int max)
{
    int k = 0;
    for (; k < max - 1 && k < 32 && w[k]; k++)
        out[k] = w[k] < 128 ? (char)w[k] : '?';
    out[k] = 0;
}

/* the i-th family of the added faces the serving process sees (each family once) */
static struct added *added_family(int i)
{
    int pid = serving_pid();
    for (struct added *a = addeds; a; a = a->next) {
        if (!seen_by(a, pid))
            continue;
        int first = 1;
        for (struct added *b = addeds; b != a; b = b->next)
            if (seen_by(b, pid) && name_eq(b->info.family, a->info.family))
                first = 0;
        if (first && !i--)
            return a;
    }
    return 0;
}

int font_family(int i, char *out, int max, int *fixed)
{
    if (i >= 0 && (size_t)i >= NFAM) {
        struct added *a = added_family(i - (int)NFAM);
        if (!a)
            return -1;
        ascii_name(a->info.family, out, max);
        *fixed = a->info.fixed != 0;
        return 1;
    }
    if (i < 0 || (size_t)i >= NFAM)
        return -1;
    if (!face_load(i, 0))
        return 0;
    const char *p = families[i].names, *bar = strchr(p, '|');
    int l = bar ? (int)(bar - p) : (int)strlen(p);
    if (l >= max)
        l = max - 1;
    memcpy(out, p, (size_t)l);
    out[l] = 0;
    *fixed = families[i].fixed;
    return 1;
}

/* a family's regular face there (its first name exactly, case ignored) */
int font_has_family(const char *name)
{
    size_t n = strlen(name);
    char an[64];
    for (struct added *a = addeds; a; a = a->next)
        if (seen_by(a, serving_pid()) && (ascii_name(a->info.family, an, sizeof an), !strcasecmp(an, name)))
            return 1;
    for (size_t i = 0; i < NFAM; i++)
        if (!strncasecmp(families[i].names, name, n) && (!families[i].names[n] || families[i].names[n] == '|'))
            return face_load((int)i, 0) != 0;
    return 0;
}

static struct font *realize_added(const struct logfont *lf, struct added *a);

static struct font *realize_metrics(struct font *f, const struct logfont *lf, int bold, int fixed, int ff, int symbol);

static struct font *realize_added(const struct logfont *lf, struct added *a)
{
    struct font *f = calloc(1, sizeof *f);
    if (!f)
        return 0;
    f->lf = *lf;
    f->fam = -1, f->face = &a->face, f->add = a;
    f->style = added_bold(a) | (a->info.italic ? 2 : 0);
    return realize_metrics(f, lf, added_bold(a), a->info.fixed, ff_of_class(a->info.ff), a->info.symbol);
}

struct font *font_realize(const struct logfont *lf)
{
    struct added *a = addeds ? added_for(lf, serving_pid()) : 0;
    for (struct font *f = fonts; f; f = f->next)
        if (f->add == a && !memcmp(&f->lf, lf, sizeof *lf))
            return f;
    if (a)
        return realize_added(lf, a);
    int fam = family_of(lf->face, (lf->pitch_family & 3) == 1 /* FIXED_PITCH */);
    if (families[fam].like >= 0 && !face_load(fam, 0))
        fam = families[fam].like;       /* (Georgia without its file: Times New Roman) */
    int bold = lf->weight >= 600, italic = lf->italic != 0;
    int style = bold | italic << 1;
    struct face *fc = 0;
    const char *ui = getenv("NOT_UI_FONT");
    if (fam == 0 && !(ui && !strcmp(ui, "none"))) {       /* (the system's faces: NOT's own, if there) */
        if ((fc = face_load(UI_FAM, style)) || (style && (fc = face_load(UI_FAM, style = bold))) ||
            (style && (fc = face_load(UI_FAM, style = 0))))
            fam = UI_FAM;
        else
            style = bold | italic << 1;
    }
    if (!fc)
        fc = face_load(fam, style);
    if (!fc && style == 3)
        fc = face_load(fam, style = 1);
    if (!fc && style)
        fc = face_load(fam, style = 0);
    if (!fc && fam)
        fc = face_load(fam = 0, style = bold);
    if (!fc && fam == 0 && style)
        fc = face_load(0, style = 0);
    if (!fc)
        return 0;
    struct font *f = calloc(1, sizeof *f);
    if (!f)
        return 0;
    f->lf = *lf;
    f->fam = fam, f->style = style, f->face = fc;
    return realize_metrics(f, lf, bold, families[fam].fixed, families[fam].ff, families[fam].symbol);
}

static struct font *realize_metrics(struct font *f, const struct logfont *lf, int bold, int fixed, int ff, int symbol)
{
    struct face *fc = f->face;
    int style = f->style;
    int h = lf->height;
    float cell = (float)(fc->win_ascent + fc->win_descent);
    if (h < 0)
        f->scale = (float)-h / (float)fc->em;
    else
        f->scale = (float)(h ? h : 16) / cell;
    struct textmetric *t = &f->tm;
    t->ascent = iround((float)fc->win_ascent * f->scale);
    t->descent = iround((float)fc->win_descent * f->scale);
    t->height = t->ascent + t->descent;
    t->internal_leading = t->height - iround((float)fc->em * f->scale);
    if (t->internal_leading < 0)
        t->internal_leading = 0;
    t->external_leading = iround((float)fc->line_gap * f->scale);
    t->ave_char_width = iround((float)fc->avg_width * f->scale);
    if (t->ave_char_width < 1)
        t->ave_char_width = 1;
    t->max_char_width = iround((float)fc->max_width * f->scale);
    t->weight = bold && (style & 1) ? 700 : 400;
    if (!(style & 1) && lf->weight)
        t->weight = lf->weight < 600 ? lf->weight : 400;
    t->italic = (style & 2) ? 1 : 0;
    t->underlined = lf->underline ? 1 : 0;
    t->struck_out = lf->strike_out ? 1 : 0;
    t->first_char = 0x20;
    t->last_char = 0xFFFC;
    t->default_char = 0x1F;
    t->break_char = 0x20;
    /* TMPF_FIXED_PITCH (1) set means variable pitch; TMPF_VECTOR 2, TMPF_TRUETYPE 4; the family */
    t->pitch_and_family = (uint8_t)((fixed ? 0 : 1) | 2 | 4 | ff);
    t->char_set = symbol ? 2 /* SYMBOL_CHARSET */ : 0;
    t->digitized_aspect = 96;
    f->underline_size = iround((float)fc->em * f->scale / 14.0f);
    if (f->underline_size < 1)
        f->underline_size = 1;
    f->underline_pos = t->descent / 2 > 0 ? t->descent / 2 : 1;
    f->next = fonts;
    fonts = f;
    return f;
}

const struct textmetric *font_metrics(struct font *f)
{
    return &f->tm;
}

/* the face name the realised font has (UTF-16, without its 0): its length */
int font_face_name(struct font *f, uint16_t *out, int max)
{
    if (f->add) {
        int i = 0;
        for (; i < 32 && f->add->info.family[i] && i < max; i++)
            out[i] = f->add->info.family[i];
        return i;
    }
    const char *n = families[f->fam].names;
    int i = 0;
    for (; n[i] && n[i] != '|' && i < max; i++)
        out[i] = (uint16_t)n[i];
    return i;
}

static struct glyph *glyph(struct font *f, uint32_t ch)
{
    struct glyph **slot = &f->hash[ch & 255];
    for (struct glyph *g = *slot; g; g = g->next)
        if (g->ch == ch)
            return g;
    struct glyph *g = calloc(1, sizeof *g);
    if (!g)
        return 0;
    g->ch = ch;
    if (f->add) {                       /* (the helper's: checked there) */
        fontd_glyph(f->add->id, f->add->gen, f->scale, ch, f->tm.char_set == 2, &g->advance, &g->w, &g->h, &g->x,
                    &g->y, &g->bits);
        if (!g->bits)
            g->w = g->h = 0;
        g->next = *slot;
        *slot = g;
        return g;
    }
    stbtt_fontinfo *in = &f->face->info;
    int gi;
    if (ch & FONT_GLYPH_INDEX)                      /* (an index already: Uniscribe's) */
        gi = (int)(ch & 0xFFFF);
    else {
        gi = stbtt_FindGlyphIndex(in, (int)ch);
        if (!gi && f->tm.char_set == 2)             /* (symbol fonts: their characters at U+F000 and up too) */
            gi = stbtt_FindGlyphIndex(in, (int)(0xF000 | (ch & 0xFF)));
        if (!gi && ch != ' ')
            gi = stbtt_FindGlyphIndex(in, '?');     /* (a missing character: drawn as its stand-in) */
    }
    int adv, lsb, x0, y0, x1, y1;
    stbtt_GetGlyphHMetrics(in, gi, &adv, &lsb);
    g->advance = iround((float)adv * f->scale);
    stbtt_GetGlyphBitmapBox(in, gi, f->scale, f->scale, &x0, &y0, &x1, &y1);
    if (x1 > x0 && y1 > y0 && (x1 - x0) < 4096 && (y1 - y0) < 4096) {
        g->w = x1 - x0, g->h = y1 - y0, g->x = x0, g->y = y0;
        g->bits = calloc((size_t)g->w * (size_t)g->h, 1);
        if (g->bits)
            stbtt_MakeGlyphBitmap(in, g->bits, g->w, g->h, g->w, f->scale, f->scale, gi);
        else
            g->w = g->h = 0;
    }
    g->next = *slot;
    *slot = g;
    return g;
}

int font_advance(struct font *f, uint32_t ch)
{
    struct glyph *g = glyph(f, ch);
    return g ? g->advance : 0;
}

const uint8_t *font_glyph(struct font *f, uint32_t ch, int *w, int *h, int *x, int *y)
{
    struct glyph *g = glyph(f, ch);
    if (!g || !g->bits)
        return 0;
    *w = g->w, *h = g->h, *x = g->x, *y = g->y;
    return g->bits;
}

void font_underline(struct font *f, int *pos, int *size)
{
    *pos = f->underline_pos;
    *size = f->underline_size;
}

int font_glyph_index(struct font *f, uint32_t ch)
{
    if (f->add)
        return fontd_index(f->add->id, f->add->gen, ch, f->tm.char_set == 2);
    stbtt_fontinfo *in = &f->face->info;
    int gi = stbtt_FindGlyphIndex(in, (int)ch);
    if (!gi && f->tm.char_set == 2)
        gi = stbtt_FindGlyphIndex(in, (int)(0xF000 | (ch & 0xFF)));
    return gi;
}

long font_data(struct font *f, uint32_t tag, uint32_t offset, uint8_t *buf, uint32_t n)
{
    struct face *fc = f->face;
    const uint8_t *at = fc->data;
    size_t size = fc->len;
    if (tag) {                          /* (GDI's DWORD: the tag's bytes in order, as in the file's directory) */
        const uint8_t *d = fc->data + fc->info.fontstart;
        if ((size_t)fc->info.fontstart + 12 > fc->len)
            return -1;
        int nt = be16(d + 4), found = 0;
        for (int i = 0; i < nt && (size_t)(fc->info.fontstart + 12 + 16 * (i + 1)) <= fc->len; i++) {
            const uint8_t *e = d + 12 + 16 * i;
            if (e[0] != (uint8_t)tag || e[1] != (uint8_t)(tag >> 8) || e[2] != (uint8_t)(tag >> 16) ||
                e[3] != (uint8_t)(tag >> 24))
                continue;
            uint32_t start = (uint32_t)e[8] << 24 | (uint32_t)e[9] << 16 | (uint32_t)e[10] << 8 | e[11];
            uint32_t length = (uint32_t)e[12] << 24 | (uint32_t)e[13] << 16 | (uint32_t)e[14] << 8 | e[15];
            if ((size_t)start + length > fc->len)
                return -1;
            at = fc->data + start, size = length, found = 1;
            break;
        }
        if (!found)
            return -1;
    }
    if (offset > size)
        return -1;
    if (!buf)
        return (long)(size - offset);
    if (n > size - offset)
        n = (uint32_t)(size - offset);
    memcpy(buf, at + offset, n);
    return n;
}

/* ---- adding and removing (AddFontResource, AddFontMemResourceEx) ---- */

static int add_bytes(uint8_t *data, size_t n, const char *path, uint64_t mem, int pid)
{
    struct fontd_info info;
    unsigned gen;
    int faces = 0, total = 1;
    for (int i = 0; i < total && i < 64; i++) {
        int id = fontd_load(data, n, i, &info, &gen);
        if (id < 0) {
            if (!i)
                break;
            continue;
        }
        total = info.faces;
        struct added *a = calloc(1, sizeof *a);
        uint8_t *copy = i ? malloc(n) : data;               /* (each face its bytes: the first takes these) */
        if (!a || !copy) {
            free(a);
            fontd_free(id, gen);
            continue;
        }
        if (i)
            memcpy(copy, data, n);
        a->info = info, a->id = id, a->gen = gen, a->mem = mem, a->pid = pid, a->refs = 1;
        snprintf(a->path, sizeof a->path, "%s", path);
        struct face *fc = &a->face;
        fc->file = a->path, fc->tried = 1, fc->data = copy, fc->len = n;
        fc->info.fontstart = (int)info.fontstart;
        fc->em = info.em, fc->win_ascent = info.win_ascent, fc->win_descent = info.win_descent;
        fc->line_gap = info.line_gap, fc->avg_width = info.avg_width, fc->max_width = info.max_width;
        a->next = addeds;
        addeds = a;
        faces++;
    }
    if (!faces)
        free(data);
    return faces;
}

int font_add_file(const char *path, int pid)
{
    int n = 0;
    for (struct added *a = addeds; a; a = a->next)
        if (a->pid == pid && !a->mem && !strcmp(a->path, path) && fontd_alive(a->gen))
            a->refs++, n++;
    if (n)
        return n;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 12 || st.st_size > (64 << 20)) {
        if (fd >= 0)
            close(fd);
        return 0;
    }
    uint8_t *b = malloc((size_t)st.st_size);
    size_t got = 0;
    while (b && got < (size_t)st.st_size) {
        ssize_t r = read(fd, b + got, (size_t)st.st_size - got);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    if (!b || got != (size_t)st.st_size) {
        free(b);
        return 0;
    }
    return add_bytes(b, got, path, 0, pid);
}

int font_add_mem(const uint8_t *data, size_t n, int pid, uint64_t *mem)
{
    uint8_t *b = n >= 12 && n <= (64u << 20) ? malloc(n) : 0;
    if (!b)
        return 0;
    memcpy(b, data, n);
    uint64_t h = next_mem++;
    int faces = add_bytes(b, n, "", h, pid);
    *mem = faces ? h : 0;
    return faces;
}

static void drop(struct added *a)
{
    for (struct font **p = &fonts; *p;) {
        struct font *f = *p;
        if (f->add != a) {
            p = &f->next;
            continue;
        }
        *p = f->next;
        for (int i = 0; i < 256; i++)
            for (struct glyph *g = f->hash[i], *nx; g; g = nx) {
                nx = g->next;
                free(g->bits);
                free(g);
            }
        free(f);
    }
    fontd_free(a->id, a->gen);
    free(a->face.data);
    free(a);
}

/* drop each added face that matches (one reference each: dropped when none is left); how many matched */
static int remove_where(const char *path, uint64_t mem, int pid, int all)
{
    int n = 0;
    for (struct added **p = &addeds; *p;) {
        struct added *a = *p;
        int hit = all ? a->pid == pid : a->pid == pid && (mem ? a->mem == mem : !a->mem && !strcmp(a->path, path));
        if (hit)
            n++;
        if (hit && (all || --a->refs <= 0 || !fontd_alive(a->gen))) {
            *p = a->next;
            drop(a);
        } else
            p = &a->next;
    }
    return n;
}

int font_remove_file(const char *path, int pid) { return remove_where(path, 0, pid, 0) > 0; }
int font_remove_mem(uint64_t mem, int pid) { return mem && remove_where(0, mem, pid, 0) > 0; }
void font_gone(int pid)
{
    if (pid)
        remove_where(0, 0, pid, 1);
}

int font_file_faces(const char *path, int pid, uint16_t (*family)[32], uint16_t (*style)[32], int *weight,
                    int *italic, int *charset, int *pitch_family, int max)
{
    int n = 0;
    for (struct added *a = addeds; a && n < max; a = a->next) {
        if (a->mem || strcmp(a->path, path) || !seen_by(a, pid))
            continue;
        memcpy(family[n], a->info.family, sizeof family[n]);
        memcpy(style[n], a->info.style, sizeof style[n]);
        weight[n] = a->info.weight ? a->info.weight : added_bold(a) ? 700 : 400;
        italic[n] = a->info.italic != 0;
        charset[n] = a->info.symbol ? 2 : 0;
        pitch_family[n] = (a->info.fixed ? 1 : 2) | ff_of_class(a->info.ff);
        n++;
    }
    return n;
}

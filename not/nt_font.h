/* NOT's win32k: fonts (nt_font.c) */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* what a logical font asks for (LOGFONTW's fields that matter here) */
struct logfont {
    int32_t height, width, escapement, orientation, weight;
    uint8_t italic, underline, strike_out, char_set, out_precision, clip_precision, quality, pitch_family;
    uint16_t face[32];                  /* (0-terminated, zero-filled: compared whole) */
};

/* TEXTMETRICW's numbers */
struct textmetric {
    int32_t height, ascent, descent, internal_leading, external_leading, ave_char_width, max_char_width, weight;
    uint8_t italic, underlined, struck_out, pitch_and_family, char_set;
    uint16_t first_char, last_char, default_char, break_char;
    int32_t digitized_aspect;
};

struct font;
int font_family(int i, char *out, int max, int *fixed);  /* (family i's first name: 1 there, 0 not, -1 past the end) */
int font_has_family(const char *name);                 /* (its regular face found) */
struct font *font_realize(const struct logfont *lf);    /* 0: no face (no fonts here) */
const struct textmetric *font_metrics(struct font *f);
int font_face_name(struct font *f, uint16_t *out, int max);
int font_advance(struct font *f, uint32_t ch);
/* a character's coverage (w x h, 0..255), its top left at (x, y) from the pen on the baseline; 0: nothing to draw */
const uint8_t *font_glyph(struct font *f, uint32_t ch, int *w, int *h, int *x, int *y);
void font_underline(struct font *f, int *pos, int *size);
/* glyph indices (ETO_GLYPH_INDEX, Uniscribe's): font_advance and font_glyph take one as FONT_GLYPH_INDEX | index */
#define FONT_GLYPH_INDEX 0x80000000u
int font_glyph_index(struct font *f, uint32_t ch);      /* 0: the font has none */
/* GetFontData: table (its tag as GDI's DWORD, 0: the whole file) from offset, n bytes into buf (0: its size);
   the bytes given, -1: no such table */
long font_data(struct font *f, uint32_t tag, uint32_t offset, uint8_t *buf, uint32_t n);

/* ---- fonts a program brings (ticket 0103): parsed by a sealed helper (nt_fontd.c) ---- */
enum { FD_LOAD = 1, FD_GLYPH = 2, FD_INDEX = 3, FD_FREE = 4 };
struct fontd_info {
    int32_t faces, em, win_ascent, win_descent, line_gap, avg_width, max_width, weight, bold, italic, fixed,
        symbol, ff;                     /* (ff: OS/2 sFamilyClass' class) */
    uint32_t fontstart;
    uint16_t family[32], style[32];     /* (name IDs 1 and 2, 0-ended) */
};
int fontd_load(const uint8_t *data, size_t n, int index, struct fontd_info *info, unsigned *gen);
void fontd_free(int id, unsigned gen);
int fontd_alive(unsigned gen);
int fontd_glyph(int id, unsigned gen, float scale, uint32_t ch, int symbol, int *adv, int *w, int *h, int *x, int *y,
                uint8_t **bits);
int fontd_index(int id, unsigned gen, uint32_t ch, int symbol);

/* the added fonts (nt_font.c): from a file (path: Linux; pid 0 everyone's, else FR_PRIVATE's process) or
   from memory (AddFontMemResourceEx: *mem its handle, always the process's); the faces added, 0: none */
int font_add_file(const char *path, int pid);
int font_remove_file(const char *path, int pid);        /* 1: was there */
int font_add_mem(const uint8_t *data, size_t n, int pid, uint64_t *mem);
int font_remove_mem(uint64_t mem, int pid);
void font_gone(int pid);                                /* a process gone: its own fonts */
/* GetFontResourceInfo: the faces added from path (seen by pid), at most max: their family and style names */
int font_file_faces(const char *path, int pid, uint16_t (*family)[32], uint16_t (*style)[32], int *weight,
                    int *italic, int *charset, int *pitch_family, int max);
int serving_pid(void);                                  /* (not.c: the process whose call is served; 0: none) */

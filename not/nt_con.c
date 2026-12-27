/* nt_con.c: consoles (CONSRV's calls, ReactOS's numbering), drawn on the Linux terminal a console program runs
   in (ticket 0084).

   A console program whose standard input and output are one terminal gets a console: a screen buffer the size of
   the terminal (its cells: a character and Windows' attributes), drawn there with VT sequences (only the cells
   the program changed: what the terminal showed before stays till written over); and, when its standard input
   is that terminal, an input buffer: the terminal's bytes (raw: no echo, no line discipline) as key events
   (INPUT_RECORDs; xterm's sequences for the arrows, Home, F1...). ReadConsole's line mode is edited here, as
   conhost does it (echo, backspace, Enter). Its children inherit it (the ConsoleHandle: CON_MAGIC + its index).
   A program whose output is not a terminal keeps the old way: no console, its handles Linux's files.

   Handles: the console's own values (IsConsoleHandle's: low bits 3): input (i << 8) | 3, output (i << 8) | 7,
   error (i << 8) | 0xB; all of a console's processes share them (opening, duplicating, closing: nothing to do).
   A call waiting for input (ReadConsole, ReadConsoleInput) is answered when it comes.
   Ctrl+C with processed input: kernel32's control routine on a new thread of each of the console's processes
   (its SetConsoleCtrlHandler handlers, else the default's ExitProcess), as CONSRV does. Screen buffers: up to 8 a console (CreateConsoleScreenBuffer's, text ones), the active one on the terminal;
   each the window (SetConsoleScreenBufferSize: accepted, not done). NOT_CONSOLE=0: none made. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "not.h"
#include "con32.h"

#define MSG_API     0x30
#define MSG_STATUS  0x34
#define MSG_DATA    0x40
#define MSG_SIZE    0x178
#define DATA_BACK   0x90                /* (the largest request, 136 bytes: what goes back) */
#define M32_STATUS  0x20                /* (a 32-bit program's message, i386's CSR_API_MESSAGE: 0200) */
#define M32_DATA    0x28

#define NCON 8
#define NREC 512
#define NATT 64
#define NSB 8                           /* screen buffers a console */
#define CON_MAGIC 0x4E4F5400ull

#define H_IN(i)  ((uint64_t)(i) << 8 | 3)
#define H_OUT(i) ((uint64_t)(i) << 8 | 7)
#define H_OUTB(i, b) ((uint64_t)(b) << 16 | (uint64_t)(i) << 8 | 7)   /* (buffer b's: CreateConsoleScreenBuffer's) */
#define H_ERR(i) ((uint64_t)(i) << 8 | 0xB)

/* input modes, output modes, key states */
#define EN_PROCESSED_INPUT 1
#define EN_LINE_INPUT 2
#define EN_ECHO_INPUT 4
#define EN_PROCESSED_OUTPUT 1
#define EN_WRAP 2
#define K_RALT 1
#define K_LALT 2
#define K_LCTRL 8
#define K_SHIFT 0x10
#define K_ENHANCED 0x100

#define ST_PENDING_ (-2)

extern const uint16_t cp437[128];

struct cell { uint16_t ch, attr; };

struct pend {                           /* a call answered later (or now) */
    struct pend *next;
    struct call *c;
    uint32_t api;
    int pid;
    uint64_t req, rep;
    uint8_t m[MSG_SIZE];
    const struct con32_api *a;          /* (a 32-bit program's call: its request's layouts, con32.h; m in x64's) */
    uint8_t h32[M32_DATA];              /* (and its message's header, i386's) */
};

struct sbuf {                           /* a screen buffer (CreateConsoleScreenBuffer's: more than one a console) */
    int used, w, h, cx, cy, curvis, cursize;
    int fit;                            /* its size the terminal's (until SetConsoleScreenBufferSize gives one) */
    int wx, wy;                         /* the window (the terminal, tw x th) on it: its top left cell */
    int lcx, lcy;                       /* the cursor when last drawn (moved since: the window follows it) */
    struct cell *cells;
    uint16_t attr;
    uint32_t out_mode;
};

static struct con {
    int used, fd, has_in;
    struct termios saved;
    int saved_ok;
    struct sbuf sb[NSB], *b;            /* b: the one a call works on (else the shown one) */
    int shown;                          /* the active one, on the terminal */
    uint8_t *dirty;                     /* (the terminal's cells to draw again: the shown buffer's window) */
    int ndirty;
    int tw, th;                         /* the terminal's size: the window's */
    int sgr;                            /* the attributes the terminal draws with now (-1 not known) */
    int shown_vis, px, py;              /* the terminal's cursor: shown, where (px -1: not known) */
    uint32_t in_mode;
    uint8_t rec[NREC][20];
    int nrec;
    uint16_t line[512];                 /* a line mode read's line, being typed */
    int nline;
    uint16_t ready[1024];               /* lines typed, not read yet */
    int nready;
    struct pend *pends;
    struct { int pid; struct obj *ev; uint64_t ctrl; } att[NATT];  /* (ctrl: kernel32's control routine) */
    uint16_t title[256];
    int ntitle;
    uint8_t ib[64];                     /* the terminal's bytes not made keys yet (a sequence's start) */
    int nib;
    uint64_t ib_at;
    char out[16384];
    size_t nout;
    char *bl;                           /* what the terminal took not yet (its writes would block): sent when it can, */
    size_t nbl, cbl;                    /* in order, never dropped (0127: a slow reader lost "ready for keys") */
    int hung;                           /* the terminal hung up: reads answered empty */
    uint64_t kill_at;                   /* a close, logoff or shutdown event sent: who is left then is ended */
} cons[NCON];

/* the processes' groups (CreateProcess's CREATE_NEW_PROCESS_GROUP: its own, else its parent's), by Linux pid; one
   not here: its own (a console's first) */
static struct { int pid, group; } groups[128];

static int group_of(int pid)
{
    for (int i = 0; i < 128; i++)
        if (groups[i].pid == pid)
            return groups[i].group;
    return pid;
}

/* basesrv's CreateProcess (nt_csr.c): a new process (pid), made by parent; newgroup: CREATE_NEW_PROCESS_GROUP */
void con_new_process(int pid, int parent, int newgroup)
{
    int g = newgroup ? pid : group_of(parent), free_ = -1;
    for (int i = 0; i < 128; i++) {
        if (groups[i].pid == pid) {
            groups[i].group = g;
            return;
        }
        if (free_ < 0 && !groups[i].pid)
            free_ = i;
    }
    if (free_ >= 0)
        groups[free_].pid = pid, groups[free_].group = g;
}

static uint64_t now_ms_(void)
{
    return not_mono() / 1000000;
}

static int hbuf;                        /* the screen buffer of the handle con_of_handle last took */

static struct con *con_of_console(uint64_t ch)
{
    if ((ch & ~0xFFull) != CON_MAGIC || (ch & 0xFF) >= NCON || !cons[ch & 0xFF].used)
        return 0;
    return &cons[ch & 0xFF];
}

/* a console handle's console (its kind: 0 input, 1 output) */
static struct con *con_of_handle(uint64_t h, int *out)
{
    if ((h & 0x10000003) != 3 || (h & ~0xFFF0Full) || ((h >> 8) & 0xFF) >= NCON || !cons[(h >> 8) & 0xFF].used)
        return 0;
    int k = (int)(h >> 2) & 3, b = (int)(h >> 16) & 0xF;
    struct con *c = &cons[(h >> 8) & 0xFF];
    if (k > 2 || b >= NSB || (b && k != 1) || !c->sb[b].used)
        return 0;
    *out = k != 0;
    hbuf = b;
    return c;
}

/* ---- the terminal: VT out ---- */

#define BL_MAX (8u << 20)              /* (a terminal that took nothing of 8 MB: given up on, said once) */

/* as much as the terminal takes now; 1: all of it */
static int out_write(struct con *k, const char *d, size_t *n)
{
    size_t at = 0;
    while (at < *n) {
        ssize_t w = write(k->fd, d + at, *n - at);
        if (w > 0)
            at += (size_t)w;
        else if (w < 0 && errno == EINTR)
            continue;
        else if (w < 0 && errno == EAGAIN)
            break;
        else {                          /* (gone: nothing more will be taken) */
            at = *n;
            break;
        }
    }
    *n -= at;
    if (*n && at)
        memmove((char *)d, d + at, *n);
    return !*n;
}

/* the backlog first, then the staged output; what is not taken joins the backlog (the poll loop's POLLOUT
   sends it: con_pollfds); NOT never waits on a terminal */
static void out_flush(struct con *k)
{
    if (k->nbl && !out_write(k, k->bl, &k->nbl)) {
        /* (still backed up: the new output after it) */
    } else if (k->nout) {
        size_t n = k->nout;
        out_write(k, k->out, &n);
        k->nout = n;
    }
    if (!k->nout)
        return;
    if (k->nbl + k->nout > k->cbl) {
        size_t c = k->cbl ? k->cbl : 65536;
        while (c < k->nbl + k->nout)
            c *= 2;
        char *b = c <= BL_MAX ? realloc(k->bl, c) : 0;
        if (!b) {
            fprintf(stderr, "not: console %d: its terminal takes nothing: %zu bytes dropped\n", (int)(k - cons),
                    k->nbl + k->nout);
            k->nbl = k->nout = 0;
            return;
        }
        k->bl = b, k->cbl = c;
    }
    memcpy(k->bl + k->nbl, k->out, k->nout);
    k->nbl += k->nout;
    k->nout = 0;
}

static void emit(struct con *k, const char *s, size_t n)
{
    if (k->nout + n > sizeof k->out)
        out_flush(k);
    if (n > sizeof k->out)
        n = sizeof k->out;
    memcpy(k->out + k->nout, s, n);
    k->nout += n;
}

static void emitf(struct con *k, const char *f, int a, int b)
{
    char t[32];
    int n = snprintf(t, sizeof t, f, a, b);
    emit(k, t, (size_t)n);
}

static void emit_utf8(struct con *k, uint32_t u)
{
    char t[4];
    size_t n;
    if (u < 0x80)
        t[0] = (char)u, n = 1;
    else if (u < 0x800)
        t[0] = (char)(0xC0 | u >> 6), t[1] = (char)(0x80 | (u & 0x3F)), n = 2;
    else
        t[0] = (char)(0xE0 | u >> 12), t[1] = (char)(0x80 | ((u >> 6) & 0x3F)), t[2] = (char)(0x80 | (u & 0x3F)), n = 3;
    emit(k, t, n);
}

/* Windows' attributes as SGR: the default (light gray on black) the terminal's own; black backgrounds its own */
static void emit_sgr(struct con *k, uint16_t a)
{
    if (k->sgr == (int)a)
        return;
    k->sgr = a;
    if ((a & 0xC0FF) == 0x07) {
        emit(k, "\033[0m", 4);
        return;
    }
    static const uint8_t ansi[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };  /* (Windows' BGR bits as ANSI's RGB order) */
    int fg = a & 0xF, bg = (a >> 4) & 0xF;
    char t[48];
    int n = snprintf(t, sizeof t, "\033[0;%d;%d%s%sm", fg == 7 ? 39 : (fg & 8 ? 90 : 30) + ansi[fg & 7],
                     bg == 0 ? 49 : (bg & 8 ? 100 : 40) + ansi[bg & 7], a & 0x4000 ? ";7" : "", a & 0x8000 ? ";4" : "");
    emit(k, t, (size_t)n);
}

static uint32_t glyph(uint16_t c)
{
    static const uint16_t low[32] = { ' ', 0x263A, 0x263B, 0x2665, 0x2666, 0x2663, 0x2660, 0x2022, 0x25D8, 0x25CB,
        0x25D9, 0x2642, 0x2640, 0x266A, 0x266B, 0x263C, 0x25BA, 0x25C4, 0x2195, 0x203C, 0x00B6, 0x00A7, 0x25AC,
        0x21A8, 0x2191, 0x2193, 0x2192, 0x2190, 0x221F, 0x2194, 0x25B2, 0x25BC };
    return c < 32 ? low[c] : c == 0x7F ? 0x2302 : c;
}

/* a buffer's size: what fits kept (top left), the cursor and the window kept within it; 0: no memory */
static int buf_resize(struct sbuf *b, int w, int h)
{
    struct cell *c = calloc((size_t)w * (size_t)h, sizeof *c);
    if (!c)
        return 0;
    for (int i = 0; i < w * h; i++)
        c[i].ch = ' ', c[i].attr = b->attr ? b->attr : 7;
    for (int y = 0; b->cells && y < h && y < b->h; y++)
        for (int x = 0; x < w && x < b->w; x++)
            c[y * w + x] = b->cells[y * b->w + x];
    free(b->cells);
    b->cells = c, b->w = w, b->h = h;
    if (b->cx >= w)
        b->cx = w - 1;
    if (b->cy >= h)
        b->cy = h - 1;
    return 1;
}

static int shown(struct con *k) { return k->b == &k->sb[k->shown]; }

/* the window kept on the buffer (a buffer smaller than the terminal: at its top left, the rest blank) */
static void win_clamp(struct con *k, struct sbuf *b)
{
    if (b->wx > b->w - k->tw)
        b->wx = b->w - k->tw;
    if (b->wy > b->h - k->th)
        b->wy = b->h - k->th;
    if (b->wx < 0)
        b->wx = 0;
    if (b->wy < 0)
        b->wy = 0;
}

static void dirty(struct con *k, int x, int y)
{
    x -= k->b->wx, y -= k->b->wy;       /* (the buffer's cell to the terminal's) */
    if (shown(k) && x >= 0 && y >= 0 && x < k->tw && y < k->th && !k->dirty[y * k->tw + x]) {
        k->dirty[y * k->tw + x] = 1;
        k->ndirty++;
    }
}

/* all of the window drawn again (the shown buffer: k->b) */
static void dirty_all(struct con *k)
{
    for (int y = 0; y < k->th; y++)
        for (int x = 0; x < k->tw; x++)
            dirty(k, k->b->wx + x, k->b->wy + y);
}

/* the terminal's size: the window's; the buffers that follow it resized; 0: no memory */
static int term_size(struct con *k, int tw, int th)
{
    uint8_t *d = calloc((size_t)tw * (size_t)th, 1);
    if (!d)
        return 0;
    free(k->dirty);
    k->dirty = d, k->ndirty = 0, k->tw = tw, k->th = th;
    for (int i = 0; i < NSB; i++) {
        struct sbuf *b = &k->sb[i];
        if (b->used && b->fit && (b->w != tw || b->h != th))
            buf_resize(b, tw, th);
        if (b->used)
            win_clamp(k, b);
    }
    return 1;
}

/* the changed cells drawn, the cursor put */
static void render_shown(struct con *k);
static void render(struct con *k)
{
    struct sbuf *was = k->b;
    k->b = &k->sb[k->shown];
    render_shown(k);
    k->b = was;
}

static void render_shown(struct con *k)
{
    struct winsize ws;
    struct sbuf *b = k->b;
    if (!ioctl(k->fd, TIOCGWINSZ, &ws) && ws.ws_col && ws.ws_row && (ws.ws_col != k->tw || ws.ws_row != k->th) &&
        term_size(k, ws.ws_col, ws.ws_row)) {
        dirty_all(k);                   /* (the terminal resized: all of it again) */
        k->px = -1;
    }
    if (b->cx != b->lcx || b->cy != b->lcy) {   /* (the cursor moved: the window follows it, as Windows' does) */
        int wx = b->wx, wy = b->wy;
        if (b->cx < b->wx)
            b->wx = b->cx;
        else if (b->cx >= b->wx + k->tw)
            b->wx = b->cx - k->tw + 1;
        if (b->cy < b->wy)
            b->wy = b->cy;
        else if (b->cy >= b->wy + k->th)
            b->wy = b->cy - k->th + 1;
        win_clamp(k, b);
        if (wx != b->wx || wy != b->wy)
            dirty_all(k);
        b->lcx = b->cx, b->lcy = b->cy;
    }
    for (int i = 0; k->ndirty && i < k->tw * k->th; i++) {
        if (!k->dirty[i])
            continue;
        k->dirty[i] = 0;
        k->ndirty--;
        int x = i % k->tw, y = i / k->tw, bx = b->wx + x, by = b->wy + y;
        struct cell c = bx < b->w && by < b->h ? b->cells[by * b->w + bx] : (struct cell){ ' ', 7 };
        if (x != k->px || y != k->py)
            emitf(k, "\033[%d;%dH", y + 1, x + 1);
        emit_sgr(k, c.attr);
        emit_utf8(k, glyph(c.ch));
        k->px = x + 1 < k->tw ? x + 1 : -1, k->py = y;
    }
    int tx = b->cx - b->wx, ty = b->cy - b->wy, vis = b->curvis && tx >= 0 && ty >= 0 && tx < k->tw && ty < k->th;
    if (vis && (tx != k->px || ty != k->py)) {
        emitf(k, "\033[%d;%dH", ty + 1, tx + 1);
        k->px = tx, k->py = ty;
    }
    if (vis != k->shown_vis) {
        emit(k, vis ? "\033[?25h" : "\033[?25l", 6);
        k->shown_vis = vis;
    }
    out_flush(k);
}

/* the terminal's lines up one (a line feed on its last line), what was to draw drawn first */
static void term_scroll(struct con *k)
{
    render(k);
    emit_sgr(k, 7);
    emitf(k, "\033[%d;%dH\n", k->th, 1);
    k->px = -1;
}

/* the buffer up a line. Its window at its bottom: the terminal scrolled too; else the window drawn again */
static void scroll_up(struct con *k)
{
    struct sbuf *b = k->b;
    int same = shown(k) && b->wy + k->th == b->h;   /* (another buffer: its cells only) */
    if (same)
        term_scroll(k);
    memmove(b->cells, b->cells + b->w, (size_t)b->w * (size_t)(b->h - 1) * sizeof *b->cells);
    for (int x = 0; x < b->w; x++) {
        b->cells[(b->h - 1) * b->w + x] = (struct cell){ ' ', b->attr };
        if (b->attr != 7 || b->wx)
            dirty(k, x, b->h - 1);
    }
    if (!same)
        dirty_all(k);
}

static void newline(struct con *k)
{
    struct sbuf *b = k->b;
    b->cx = 0;
    if (b->cy + 1 >= b->h) {            /* (scrolled first: its drawing puts the cursor, which stays on the screen) */
        scroll_up(k);
        return;
    }
    if (shown(k) && b->cy == b->wy + k->th - 1) {
        /* the cursor leaves the window's last line: the window follows it down, the terminal scrolled with it */
        term_scroll(k);
        b->wy++;
        int y = b->wy + k->th - 1;      /* (its new last line: what is not blank drawn; the terminal's is blank) */
        for (int x = 0; x < k->tw; x++) {
            struct cell *c = b->wx + x < b->w ? &b->cells[y * b->w + b->wx + x] : 0;
            if (c && (c->ch != ' ' || c->attr != 7))
                dirty(k, b->wx + x, y);
        }
    }
    b->cy++;
}

static void put(struct con *k, uint16_t ch)
{
    k->b->cells[k->b->cy * k->b->w + k->b->cx] = (struct cell){ ch, k->b->attr };
    dirty(k, k->b->cx, k->b->cy);
    if (++k->b->cx >= k->b->w) {
        if (k->b->out_mode & EN_WRAP)
            newline(k);
        else
            k->b->cx = k->b->w - 1;
    }
}

/* WriteConsole's: processed output (CR, LF as CR LF, BS, TAB, BEL) or every character a cell */
static void write_chars(struct con *k, const uint16_t *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint16_t c = s[i];
        if (!(k->b->out_mode & EN_PROCESSED_OUTPUT) || c >= 0x20) {
            put(k, c);
            continue;
        }
        if (c == '\r')
            k->b->cx = 0;
        else if (c == '\n')
            newline(k);
        else if (c == '\b') {
            if (k->b->cx > 0)
                k->b->cx--;
        } else if (c == '\t') {
            do
                put(k, ' ');
            while (k->b->cx % 8 && k->b->cx < k->b->w - 1);
        } else if (c == 7)
            emit(k, "\a", 1);
        else
            put(k, c);
    }
}

/* a code page's bytes as UTF-16 (437 and 65001; others as Latin-1) */
static size_t from_cp(uint32_t cp, const uint8_t *b, size_t n, uint16_t *w)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (cp == 65001 && c >= 0xC0) {
            int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            uint32_t u = c & (0x3F >> (len - 1));
            for (int j = 1; j < len && i + 1 < n; j++)
                u = u << 6 | (b[++i] & 0x3F);
            w[o++] = u < 0x10000 ? (uint16_t)u : '?';
        } else
            w[o++] = c < 0x80 || cp == 65001 ? c : cp == 437 ? cp437[c - 0x80] : c;
    }
    return o;
}

static uint8_t to_cp(uint32_t cp, uint16_t u)
{
    if (u < 0x80)
        return (uint8_t)u;
    if (cp == 437) {
        for (int i = 0; i < 128; i++)
            if (cp437[i] == u)
                return (uint8_t)(0x80 + i);
        return '?';
    }
    return u < 0x100 ? (uint8_t)u : '?';
}

static uint32_t cp_of(int pid, int output)
{
    uint32_t *cp = console_cp(pid, output);
    return cp ? *cp : 437;
}

/* ---- the terminal: bytes in, key events ---- */

static void events_set(struct con *k)
{
    for (int i = 0; i < NATT; i++)
        if (k->att[i].pid && k->att[i].ev)
            event_obj_set(k->att[i].ev, k->nrec > 0 || k->nready > 0);
}

static void rec_push(struct con *k, int down, uint16_t vk, uint16_t sc, uint16_t ch, uint32_t state)
{
    if (k->nrec >= NREC)
        return;
    uint8_t *r = k->rec[k->nrec++];
    memset(r, 0, 20);
    r[0] = 1;                           /* KEY_EVENT */
    *(uint32_t *)(r + 4) = (uint32_t)down;
    *(uint16_t *)(r + 8) = 1;
    *(uint16_t *)(r + 10) = vk;
    *(uint16_t *)(r + 12) = sc;
    *(uint16_t *)(r + 14) = ch;
    *(uint32_t *)(r + 16) = state;
}

static void key(struct con *k, uint16_t vk, uint16_t ch, uint32_t state)
{
    uint16_t sc = w32k_vk_scan(vk);
    rec_push(k, 1, vk, sc, ch, state);
    rec_push(k, 0, vk, sc, ch, state);
}

static void char_key(struct con *k, uint32_t ch, uint32_t state)
{
    uint16_t vk = 0, sc = 0;
    int shift = 0;
    if (ch < 0x80 && w32k_char_key(ch, &vk, &sc, &shift)) {
        if (shift)
            state |= K_SHIFT;
        rec_push(k, 1, vk, sc, (uint16_t)ch, state);
        rec_push(k, 0, vk, sc, (uint16_t)ch, state);
    } else
        key(k, 0, ch < 0x10000 ? (uint16_t)ch : '?', state);
}

/* Ctrl+C: as CONSRV, kernel32's control routine (ConsoleControlDispatcher(CTRL_C_EVENT)) run on a new thread
   of each process (its handlers, else ExitProcess); a process without one: SIGINT */
/* a control event to the console's processes (group: those of that process group only; 0: all), on a thread of
   their own (kernel32's dispatcher); one without it: the Linux signal for it */
static void ctrl_event(struct con *k, uint32_t event, int group)
{
    for (int i = 0; i < NATT; i++)
        if (k->att[i].pid && (!group || group_of(k->att[i].pid) == group) &&
            !(k->att[i].ctrl && thread_inject(k->att[i].pid, k->att[i].ctrl, event)))
            kill(k->att[i].pid, event <= 1 ? SIGINT : event == 2 ? SIGHUP : SIGTERM);
}

static void ctrl_c(struct con *k, uint32_t event) { ctrl_event(k, event, 0); }

/* close (2: the terminal gone), logoff (5) or shutdown (6): told, then who is left after conhost's time (5 s; 20
   for the others, as Windows' WaitToKillAppTimeout) ended, as Windows ends them */
static void con_closing(struct con *k, uint32_t event)
{
    if (k->kill_at)
        return;
    ctrl_event(k, event, 0);
    k->kill_at = now_ms_() + (event == 2 ? 5000 : 20000);
}

/* logoff (NOT's SIGHUP) or shutdown (its SIGTERM): to every console; the consoles left (0: NOT may go) */
int con_session_end(uint32_t event)
{
    int n = 0;
    for (int i = 0; i < NCON; i++)
        if (cons[i].used) {
            con_closing(&cons[i], event);
            n++;
        }
    return n;
}

/* an xterm sequence (CSI or SS3: its parameters, its final byte) as a key */
static void csi_key(struct con *k, const uint8_t *p, int n, uint8_t fin)
{
    int a[2] = { 0, 0 }, na = 0;
    for (int i = 0; i < n && na < 2; i++) {
        if (p[i] >= '0' && p[i] <= '9')
            a[na] = a[na] * 10 + (p[i] - '0');
        else if (p[i] == ';')
            na++;
    }
    int mod = a[1] > 1 ? a[1] - 1 : 0;
    uint32_t st = (mod & 1 ? K_SHIFT : 0) | (mod & 2 ? K_LALT : 0) | (mod & 4 ? K_LCTRL : 0);
    uint16_t vk = 0;
    switch (fin) {
    case 'A': vk = 0x26; break;
    case 'B': vk = 0x28; break;
    case 'C': vk = 0x27; break;
    case 'D': vk = 0x25; break;
    case 'H': vk = 0x24; break;
    case 'F': vk = 0x23; break;
    case 'P': case 'Q': case 'R': case 'S': vk = (uint16_t)(0x70 + (fin - 'P')); break;
    case 'Z': key(k, 0x09, 9, K_SHIFT); return;
    case '~': {
        static const struct { uint8_t n; uint8_t vk; } t[] = { { 1, 0x24 }, { 7, 0x24 }, { 2, 0x2D }, { 3, 0x2E },
            { 4, 0x23 }, { 8, 0x23 }, { 5, 0x21 }, { 6, 0x22 }, { 11, 0x70 }, { 12, 0x71 }, { 13, 0x72 },
            { 14, 0x73 }, { 15, 0x74 }, { 17, 0x75 }, { 18, 0x76 }, { 19, 0x77 }, { 20, 0x78 }, { 21, 0x79 },
            { 23, 0x7A }, { 24, 0x7B } };
        for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
            if (t[i].n == a[0])
                vk = t[i].vk;
        break;
    }
    }
    if (!vk)
        return;
    if (vk < 0x70)
        st |= K_ENHANCED;
    key(k, vk, 0, st);
}

/* the bytes kept made keys; force: a lone ESC (or a sequence cut short) taken as it is */
static void decode(struct con *k, int force)
{
    while (k->nib > 0) {
        uint8_t *b = k->ib;
        int used = 1;
        if (b[0] == 0x1B) {
            if (k->nib == 1) {
                if (!force)
                    break;
                key(k, 0x1B, 0x1B, 0);
            } else if (b[1] == '[' || b[1] == 'O') {
                int j = 2;
                while (j < k->nib && b[j] >= 0x20 && b[j] <= 0x3F)
                    j++;
                if (j >= k->nib) {
                    if (!force)
                        break;
                    key(k, 0x1B, 0x1B, 0);
                } else {
                    csi_key(k, b + 2, j - 2, b[j]);
                    used = j + 1;
                }
            } else {                    /* ESC and a character: Alt and it */
                if (b[1] >= 0x20 && b[1] < 0x7F)
                    char_key(k, b[1], K_LALT);
                used = 2;
            }
        } else if (b[0] >= 0x80) {
            int len = b[0] >= 0xF0 ? 4 : b[0] >= 0xE0 ? 3 : b[0] >= 0xC0 ? 2 : 1;
            if (k->nib < len && !force)
                break;
            if (k->nib >= len && len > 1) {
                uint32_t u = b[0] & (0x3F >> (len - 1));
                for (int j = 1; j < len; j++)
                    u = u << 6 | (b[j] & 0x3F);
                char_key(k, u, 0);
                used = len;
            }
        } else if (b[0] == '\r' || b[0] == '\n')
            key(k, 0x0D, '\r', 0);
        else if (b[0] == 0x7F || b[0] == 0x08)
            key(k, 0x08, 8, 0);
        else if (b[0] == '\t')
            key(k, 0x09, 9, 0);
        else if (b[0] == 3 && (k->in_mode & EN_PROCESSED_INPUT))
            ctrl_c(k, 0 /* CTRL_C_EVENT */);
        else if (b[0] >= 1 && b[0] <= 26)
            key(k, (uint16_t)('A' + b[0] - 1), b[0], K_LCTRL);
        else if (b[0] < 0x20)
            key(k, 0, b[0], K_LCTRL);
        else
            char_key(k, b[0], 0);
        memmove(b, b + used, (size_t)(k->nib - used));
        k->nib -= used;
    }
    k->ib_at = k->nib ? now_ms_() : 0;
}

/* ---- calls answered: the message's buffers (in it, or the client's memory) ---- */

/* a 32-bit program's request: a field's offset in its i386 layout as x64's (the field it is in), -1: none */
static long c32_off(const struct con32_api *a, uint64_t o32)
{
    for (int i = a->first; i < a->first + a->n; i++) {
        const struct con32_field *f = &con32_f[i];
        if (o32 >= f->o32 && o32 < (uint64_t)f->o32 + f->s32)
            return f->o64 + (long)(o32 - f->o32);
    }
    return -1;
}

/* the message's own bytes (a buffer in it: WriteConsole's StaticBuffer), as an offset in m; 0: not in it */
static int in_msg(struct pend *p, uint64_t a, size_t n, size_t *off)
{
    if (!p->a) {
        if (a >= p->req && a + n <= p->req + MSG_SIZE)
            return *off = a - p->req, 1;
        return 0;
    }
    if (a < p->req + M32_DATA || a + n > p->req + M32_DATA + p->a->size32)
        return 0;
    long o = c32_off(p->a, a - p->req - M32_DATA), e = c32_off(p->a, a + n - 1 - p->req - M32_DATA);
    if (o < 0 || e != o + (long)n - 1)  /* (within one field: a buffer, not across a widened one) */
        return 0;
    return *off = MSG_DATA + (size_t)o, 1;
}

/* a 32-bit program's request in x64's layout (in), back in its own (out): handles widened with their sign */
static void c32_conv(const struct con32_api *a, uint8_t *m64, uint8_t *m32, int out)
{
    for (int i = a->first; i < a->first + a->n; i++) {
        const struct con32_field *f = &con32_f[i];
        if (f->s64 == f->s32)
            out ? memcpy(m32 + f->o32, m64 + f->o64, f->s32) : memcpy(m64 + f->o64, m32 + f->o32, f->s64);
        else if (out)
            memcpy(m32 + f->o32, m64 + f->o64, 4);
        else {
            uint32_t v;
            memcpy(&v, m32 + f->o32, 4);
            uint64_t w = f->sx ? (uint64_t)(int64_t)(int32_t)v : v;
            memcpy(m64 + f->o64, &w, 8);
        }
    }
}

static void cput(struct pend *p, uint64_t a, const void *d, size_t n)
{
    size_t o;
    if (in_msg(p, a, n, &o))
        memcpy(p->m + o, d, n);
    else
        poke(p->pid, a, d, n);
}

static int cget(struct pend *p, uint64_t a, void *d, size_t n)
{
    size_t o;
    if (in_msg(p, a, n, &o)) {
        memcpy(d, p->m + o, n);
        return 0;
    }
    return peek(p->pid, a, d, n);
}

static void reply(struct pend *p, uint32_t st)
{
    *(uint32_t *)(p->m + MSG_STATUS) = st;
    int bad;
    if (p->a) {                         /* (a 32-bit program's: its header, the request in its layout again) */
        uint8_t m32[M32_DATA + 256] = { 0 };
        memcpy(m32, p->h32, M32_DATA);
        *(uint32_t *)(m32 + M32_STATUS) = st;
        size_t n = p->a->size32 < 256 ? p->a->size32 : 256;
        if (peek(p->pid, p->req + M32_DATA, m32 + M32_DATA, n))   /* (its own bytes where no field is converted) */
            memset(m32 + M32_DATA, 0, n);
        c32_conv(p->a, p->m + MSG_DATA, m32 + M32_DATA, 1);
        bad = poke(p->pid, p->rep, m32, M32_DATA + n);
    } else
        bad = poke(p->pid, p->rep, p->m, MSG_DATA + DATA_BACK);
    if (bad)
        done(p->c, STATUS_ACCESS_VIOLATION);
    else
        done(p->c, STATUS_SUCCESS);
}

#define D8(o)  (*(uint8_t *)(p->m + MSG_DATA + (o)))
#define D16(o) (*(uint16_t *)(p->m + MSG_DATA + (o)))
#define D32(o) (*(uint32_t *)(p->m + MSG_DATA + (o)))
#define D64(o) (*(uint64_t *)(p->m + MSG_DATA + (o)))
#define DS16(o) (*(int16_t *)(p->m + MSG_DATA + (o)))

/* line mode's editing: the events taken till a line is typed (echoed if asked); 1: one is ready */
static int cook(struct con *k)
{
    int took = 0;
    while (!k->nready && k->nrec) {
        uint8_t *r = k->rec[0];
        int down = *(uint32_t *)(r + 4) != 0;
        uint16_t ch = *(uint16_t *)(r + 14);
        memmove(k->rec, k->rec + 1, (size_t)(--k->nrec) * 20);
        took = 1;
        if (!down || !ch)
            continue;
        int echo = (k->in_mode & EN_ECHO_INPUT) != 0;
        if (ch == '\r') {
            for (int i = 0; i < k->nline && k->nready < 1022; i++)
                k->ready[k->nready++] = k->line[i];
            k->ready[k->nready++] = '\r';
            k->ready[k->nready++] = '\n';
            k->nline = 0;
            if (echo) {
                static const uint16_t crlf[2] = { '\r', '\n' };
                write_chars(k, crlf, 2);
            }
        } else if (ch == 8) {
            if (k->nline > 0) {
                k->nline--;
                if (echo) {
                    static const uint16_t bs[3] = { '\b', ' ', '\b' };
                    if (k->b->cx == 0 && k->b->cy > 0) {      /* (the line wrapped: back to the line above) */
                        k->b->cy--, k->b->cx = k->b->w - 1;
                        put(k, ' ');
                        k->b->cy--, k->b->cx = k->b->w - 1;
                    } else
                        write_chars(k, bs, 3);
                }
            }
        } else if (ch >= 0x20 || ch == '\t') {
            if (k->nline < (int)(sizeof k->line / 2) - 2) {
                k->line[k->nline++] = ch;
                if (echo)
                    write_chars(k, &ch, 1);
            }
        }
    }
    if (took)
        render(k);
    return k->nready > 0;
}

/* ReadConsole: 1 answered */
static int read_console(struct con *k, struct pend *p)
{
    int uni = D8(132) != 0;
    uint32_t room = D32(112) / (uni ? 2 : 1), cp = cp_of(p->pid, 0);
    uint64_t buf = D64(104);
    uint16_t got[1024];
    uint32_t n = 0;
    if (room > 1024)
        room = 1024;
    if (k->in_mode & EN_LINE_INPUT) {
        if (!k->nready && !cook(k))
            return 0;
        n = room < (uint32_t)k->nready ? room : (uint32_t)k->nready;
        memcpy(got, k->ready, n * 2);
        memmove(k->ready, k->ready + n, (size_t)(k->nready - (int)n) * 2);
        k->nready -= (int)n;
    } else {
        while (n < room && k->nrec) {
            uint8_t *r = k->rec[0];
            if (*(uint32_t *)(r + 4) && *(uint16_t *)(r + 14))
                got[n++] = *(uint16_t *)(r + 14);
            memmove(k->rec, k->rec + 1, (size_t)(--k->nrec) * 20);
        }
        if (!n)
            return 0;
    }
    if (uni)
        cput(p, buf, got, n * 2);
    else {
        uint8_t b[1024];
        for (uint32_t i = 0; i < n; i++)
            b[i] = to_cp(cp, got[i]);
        cput(p, buf, b, n);
    }
    D32(112) = n * (uni ? 2 : 1);
    D32(128) = 0;
    events_set(k);
    reply(p, STATUS_SUCCESS);
    return 1;
}

/* GetConsoleInput (ReadConsoleInput, PeekConsoleInput): 1 answered */
static int get_input(struct con *k, struct pend *p)
{
    uint32_t want = D32(128), flags = D16(132);
    int uni = D8(134) != 0;
    if (!k->nrec && !(flags & 2))       /* (CONSOLE_READ_NOWAIT: none is an answer) */
        return 0;
    uint32_t n = want < (uint32_t)k->nrec ? want : (uint32_t)k->nrec, cp = cp_of(p->pid, 0);
    uint64_t at = D64(120);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t r[20];
        memcpy(r, k->rec[i], 20);
        if (!uni)
            *(uint16_t *)(r + 14) = to_cp(cp, *(uint16_t *)(r + 14));
        cput(p, at + i * 20, r, 20);
    }
    if (!(flags & 1)) {                 /* (CONSOLE_READ_NOREMOVE: they stay) */
        memmove(k->rec, k->rec + n, (size_t)(k->nrec - (int)n) * 20);
        k->nrec -= (int)n;
    }
    D32(128) = n;
    events_set(k);
    reply(p, STATUS_SUCCESS);
    return 1;
}

static int try_pend(struct con *k, struct pend *p)
{
    if (k->hung && !k->nrec && !k->nready) {    /* (the terminal gone: nothing more comes; ReadFile's end) */
        D32(p->api == 541 ? 112 : 128) = 0;
        reply(p, STATUS_SUCCESS);
        return 1;
    }
    return p->api == 541 ? read_console(k, p) : get_input(k, p);
}

/* the waiting calls answered that can be */
static void serve(struct con *k)
{
    for (int more = 1; more;) {
        more = 0;
        for (struct pend **pp = &k->pends; *pp;) {
            struct pend *p = *pp;
            if (try_pend(k, p)) {
                *pp = p->next;
                free(p);
                more = 1;
            } else
                pp = &p->next;
        }
    }
    events_set(k);
}

/* ---- the console's processes ---- */

static void con_free(struct con *k)
{
    for (struct pend *p = k->pends, *nx; p; p = nx) {
        nx = p->next;
        done(p->c, STATUS_SUCCESS);     /* (its process gone: no one to answer) */
        free(p);
    }
    emit_sgr(k, 7);
    if (!k->shown_vis)
        emit(k, "\033[?25h", 6);
    out_flush(k);
    for (int t = 0; k->nbl && t < 20; t++) {    /* (the console's end: its backlog given 2 s to go) */
        struct pollfd q = { k->fd, POLLOUT, 0 };
        if (poll(&q, 1, 100) > 0 && (q.revents & (POLLHUP | POLLERR)))
            break;
        out_flush(k);
    }
    if (k->saved_ok)
        tcsetattr(k->fd, TCSANOW, &k->saved);
    close(k->fd);
    for (int b = 0; b < NSB; b++)
        free(k->sb[b].cells);
    free(k->dirty);
    free(k->bl);
    k->bl = 0, k->nbl = k->cbl = 0;
    memset(k, 0, sizeof *k);
}

static int attach(struct con *k, int pid, uint64_t ctrl, uint64_t *ev)
{
    for (int i = 0; i < NATT; i++)
        if (k->att[i].pid == pid) {     /* (connected again: a 32-bit program's i386 kernel32 after its 64-bit
                                           side's, 0225: its wait event and control routine the ones kept) */
            *ev = event_new(pid, k->nrec > 0 || k->nready > 0, 1);
            if (k->att[i].ev)
                obj_put(k->att[i].ev);
            k->att[i].ev = *ev ? event_ref(pid, *ev) : 0;
            if (ctrl)
                k->att[i].ctrl = ctrl;
            return 1;
        }
    for (int i = 0; i < NATT; i++)
        if (!k->att[i].pid) {
            *ev = event_new(pid, k->nrec > 0 || k->nready > 0, 1);
            k->att[i].pid = pid, k->att[i].ctrl = ctrl;
            k->att[i].ev = *ev ? event_ref(pid, *ev) : 0;
            return 1;
        }
    return 0;
}

void con_process_gone(int pid)
{
    for (int c = 0; c < NCON; c++) {
        struct con *k = &cons[c];
        if (!k->used)
            continue;
        int left = 0;
        for (int i = 0; i < NATT; i++) {
            if (k->att[i].pid == pid) {
                if (k->att[i].ev)
                    obj_put(k->att[i].ev);
                k->att[i].pid = 0, k->att[i].ev = 0;
            }
            left += k->att[i].pid != 0;
        }
        for (struct pend **pp = &k->pends; *pp;) {
            struct pend *p = *pp;
            if (p->pid == pid) {
                *pp = p->next;
                done(p->c, STATUS_SUCCESS);
                free(p);
            } else
                pp = &p->next;
        }
        if (!left)
            con_free(k);
    }
}

/* the terminal on a process's fd (opened anew: NOT's own description, its flags its own); -1 none */
static int tty_of(int pid, int fd, dev_t *dev)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/fd/%d", pid, fd);
    int t = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (t < 0 || !isatty(t) || fstat(t, &st)) {
        if (t >= 0)
            close(t);
        return -1;
    }
    *dev = st.st_rdev;
    return t;
}

/* the terminal's cursor asked (DSR 6): where output starts; what came before it is input (typed ahead) */
static void cursor_ask(struct con *k)
{
    emit(k, "\033[6n", 4);
    out_flush(k);
    uint8_t b[64];
    int n = 0;
    uint64_t end = now_ms_() + 300;
    for (;;) {
        uint64_t t = now_ms_();
        struct pollfd p = { k->fd, POLLIN, 0 };
        if (t >= end || poll(&p, 1, (int)(end - t)) <= 0)
            break;
        ssize_t r = read(k->fd, b + n, sizeof b - (size_t)n);
        if (r <= 0)
            break;
        n += (int)r;
        for (int i = 0; i + 1 < n; i++) {
            int row, col, len;
            if (b[i] == 0x1B && b[i + 1] == '[' && sscanf((char *)b + i, "\033[%d;%dR%n", &row, &col, &len) == 2) {
                k->b->cy = row - 1 < k->b->h ? row - 1 : k->b->h - 1;
                k->b->cx = col - 1 < k->b->w ? col - 1 : k->b->w - 1;
                memcpy(k->ib, b, (size_t)i);        /* (typed before the answer) */
                memcpy(k->ib + i, b + i + len, (size_t)(n - i - len));
                k->nib = n - len;
                decode(k, 0);
                return;
            }
        }
        if (n >= (int)sizeof b)
            break;
    }
    k->nib = n < (int)sizeof k->ib ? n : (int)sizeof k->ib;
    memcpy(k->ib, b, (size_t)k->nib);
    decode(k, 0);
    k->b->cy = k->th - 1;                     /* (no answer: at the bottom, scrolling up as a terminal does) */
    emitf(k, "\033[%d;%dH", k->th, 1);
}

/* CSR's connect for a console program: had its inherited ConsoleHandle (0: none). h: CONSOLE_START_INFO's first
   handles (ConsoleHandle, InputWaitHandle, input, output, error) filled; 0: no console of NOT's (the old way) */
int con_connect(int pid, uint64_t had, int console_app, uint64_t ctrl, uint64_t h[5])
{
    for (int c = 0; c < NCON && !had; c++)     /* (a process connecting again: the console it has, 0225) */
        for (int i = 0; cons[c].used && i < NATT && !had; i++)
            if (cons[c].att[i].pid == pid)
                had = CON_MAGIC + (uint64_t)c;
    struct con *k = con_of_console(had);
    if (had && !k)
        return 0;
    if (k) {                            /* (inherited: its handles are its parent's) */
        uint64_t ev = 0;
        if (!attach(k, pid, ctrl, &ev))
            return 0;
        int i = (int)(k - cons);
        h[0] = had, h[1] = ev, h[2] = k->has_in ? H_IN(i) : 4, h[3] = H_OUT(i), h[4] = H_ERR(i);
        return 1;
    }
    const char *e = getenv("NOT_CONSOLE");
    if (!console_app || (e && !strcmp(e, "0")))
        return 0;
    dev_t d[3] = { 0, 0, 0 };
    int t[3];
    for (int i = 0; i < 3; i++)
        t[i] = tty_of(pid, i, &d[i]);
    int o = t[0] >= 0 && t[1] >= 0 && d[0] == d[1] ? 1 : -1;  /* (input and output the same terminal: a
                                                                   person's; a pipe or a file either way: none) */
    int i = 0;
    while (i < NCON && cons[i].used)
        i++;
    if (o < 0 || i == NCON) {
        for (int j = 0; j < 3; j++)
            if (t[j] >= 0)
                close(t[j]);
        return 0;
    }
    k = &cons[i];
    memset(k, 0, sizeof *k);
    k->b = &k->sb[0], k->b->used = 1;
    k->used = 1, k->fd = t[o], k->b->attr = 7, k->sgr = -1, k->b->curvis = 1, k->shown_vis = 1, k->b->cursize = 25;
    k->px = -1, k->in_mode = 0x1F7, k->b->out_mode = EN_PROCESSED_OUTPUT | EN_WRAP;
    k->has_in = t[0] >= 0 && d[0] == d[o];
    for (int j = 0; j < 3; j++)
        if (j != o && t[j] >= 0)
            close(t[j]);
    struct winsize ws;
    if (ioctl(k->fd, TIOCGWINSZ, &ws) || !ws.ws_col || !ws.ws_row)
        ws.ws_col = 80, ws.ws_row = 25;
    k->b->fit = 1;
    if (!term_size(k, ws.ws_col, ws.ws_row) || !k->b->cells) {
        close(k->fd);
        k->used = 0;
        return 0;
    }
    if (k->has_in && !tcgetattr(k->fd, &k->saved)) {
        k->saved_ok = 1;
        struct termios r = k->saved;
        r.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        r.c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IXON);
        r.c_cc[VMIN] = 1, r.c_cc[VTIME] = 0;
        tcsetattr(k->fd, TCSANOW, &r);
        cursor_ask(k);
    } else {
        k->b->cy = k->th - 1;
        emitf(k, "\033[%d;%dH", k->th, 1);
    }
    k->px = k->b->cx, k->py = k->b->cy;
    k->b->lcx = k->b->cx, k->b->lcy = k->b->cy;
    out_flush(k);
    uint64_t ev = 0;
    attach(k, pid, ctrl, &ev);
    h[0] = CON_MAGIC + (uint64_t)i, h[1] = ev;
    h[2] = k->has_in ? H_IN(i) : 4;
    h[3] = t[1] >= 0 && d[1] == d[o] ? H_OUT(i) : 8;
    h[4] = t[2] >= 0 && d[2] == d[o] ? H_ERR(i) : 12;
    if (verbose)
        fprintf(stderr, "not: console %d for process %d: %dx%d, input %s\n", i, pid, k->b->w, k->b->h, k->has_in ? "too" : "not");
    return 1;
}

/* ---- the main loop's: the terminals' input ---- */

int con_pollfds(struct pollfd *pf, int max)
{
    int n = 0;
    for (int i = 0; i < NCON && n < max; i++)
        if (cons[i].used && (cons[i].has_in || cons[i].nbl))
            pf[n++] = (struct pollfd){ cons[i].fd, (short)((cons[i].has_in ? POLLIN : 0) | (cons[i].nbl ? POLLOUT : 0)), 0 };
    return n;
}

void con_polled(const struct pollfd *pf, int n)
{
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < NCON; i++) {
            struct con *k = &cons[i];
            if (!k->used || k->fd != pf[j].fd)
                continue;
            if (k->nbl && (pf[j].revents & POLLOUT))
                out_flush(k);           /* (the backlog: what it takes now) */
            if (k->nbl && !k->has_in && (pf[j].revents & (POLLHUP | POLLERR)))
                k->nbl = 0;             /* (an output terminal gone: nobody to take it) */
            if (!k->has_in || !(pf[j].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            ssize_t r = read(k->fd, k->ib + k->nib, sizeof k->ib - (size_t)k->nib);
            if (r > 0) {
                k->nib += (int)r;
                decode(k, k->nib == (int)sizeof k->ib);
                serve(k);
            } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                k->has_in = 0, k->hung = 1;     /* (the terminal gone: no more input; its window closed) */
                con_closing(k, 2 /* CTRL_CLOSE_EVENT */);
                serve(k);
            }
        }
    }
}

/* the ms till a lone ESC is taken as one (-1: none waiting) */
/* a process gone that never said so (killed; not NOT's child): Linux's word for it (a zombie counts as gone) */
static int pid_gone(int pid)
{
    char p[40], st[256];
    if (kill(pid, 0) && errno == ESRCH)
        return 1;
    snprintf(p, sizeof p, "/proc/%d/stat", pid);
    FILE *f = fopen(p, "r");
    if (!f)
        return 0;
    size_t n = fread(st, 1, sizeof st - 1, f);
    fclose(f);
    st[n] = 0;
    char *r = strrchr(st, ')');
    return r && r[1] == ' ' && r[2] == 'Z';
}

int con_tick(void)
{
    int best = -1;
    uint64_t now = now_ms_();
    static uint64_t checked;
    if (now - checked >= 1000) {        /* (once a second: the consoles' processes still there) */
        checked = now;
        for (int i = 0; i < NCON; i++)
            for (int j = 0; cons[i].used && j < NATT; j++)
                if (cons[i].att[j].pid && pid_gone(cons[i].att[j].pid))
                    process_gone(cons[i].att[j].pid);   /* (all NOT holds for it; its console freed if the last) */
    }
    for (int i = 0; i < NCON; i++) {
        struct con *k = &cons[i];
        if (k->used && k->kill_at) {    /* (told to close: who is left now is ended) */
            if (now >= k->kill_at) {
                for (int j = 0; j < NATT; j++)
                    if (k->att[j].pid)
                        kill(k->att[j].pid, SIGKILL);
                k->kill_at = now + 1000;    /* (again, till they are gone) */
            }
            if (best < 0 || (int)(k->kill_at - now) < best)
                best = (int)(k->kill_at - now);
        }
        if (!k->used || !k->nib || !k->ib_at)
            continue;
        if (now >= k->ib_at + 50) {
            decode(k, 1);
            serve(k);
        } else if (best < 0 || (int)(k->ib_at + 50 - now) < best)
            best = (int)(k->ib_at + 50 - now);
    }
    return best;
}

/* ---- the calls ---- */

static void clip(struct con *k, int16_t r[4])     /* (a SMALL_RECT to the buffer) */
{
    if (r[0] < 0) r[0] = 0;
    if (r[1] < 0) r[1] = 0;
    if (r[2] >= k->b->w) r[2] = (int16_t)(k->b->w - 1);
    if (r[3] >= k->b->h) r[3] = (int16_t)(k->b->h - 1);
}

static uint16_t cell_char(uint32_t cp, int uni, uint16_t v)
{
    if (uni)
        return v;
    uint8_t b = (uint8_t)v;
    uint16_t w;
    from_cp(cp, &b, 1, &w);
    return w;
}

/* a CONSRV call for one of NOT's consoles: answered (now or later), 1; -1: not one (nt_csr.c's own then) */
static int con_call_(struct call *c, uint32_t api);
int con_call(struct call *c, uint32_t api)
{
    int r = con_call_(c, api);
    for (int i = 0; i < NCON; i++)      /* (a call's buffer: the shown one again for all else) */
        if (cons[i].used)
            cons[i].b = &cons[i].sb[cons[i].shown];
    return r;
}

static int con_call_(struct call *c, uint32_t api)
{
    api &= 0xFFFF;
    if (api == 575 || api == 576 || api == 593)
        return -1;                      /* (code pages, language: nt_csr.c's) */
    struct pend *p = calloc(1, sizeof *p);
    if (!p)
        return -1;
    p->c = c, p->api = api, p->pid = c->q.pid, p->req = arg(c, 1), p->rep = arg(c, 2) ? arg(c, 2) : arg(c, 1);
    if (c->wow) {                       /* (a 32-bit program's, 0225: its request made x64's, con32.h) */
        for (size_t j = 0; j < sizeof con32_a / sizeof con32_a[0] && !p->a; j++)
            if (con32_a[j].api == api)
                p->a = &con32_a[j];
        uint8_t m32[M32_DATA + 256];
        if (!p->a || p->a->size32 > 256 || p->a->size64 > MSG_SIZE - MSG_DATA ||
            peek(p->pid, p->req, m32, M32_DATA + p->a->size32)) {
            free(p);
            return -1;
        }
        memcpy(p->h32, m32, M32_DATA);
        c32_conv(p->a, p->m + MSG_DATA, m32 + M32_DATA, 0);
    } else if (peek(p->pid, p->req, p->m, MSG_SIZE)) {
        free(p);
        return -1;
    }
    struct con *k = con_of_console(api == 547 ? D64(8) : D64(0));
    if (!k) {
        free(p);
        return -1;
    }
    int out = 0, i = (int)(k - cons);
    uint32_t st = STATUS_SUCCESS;
    struct con *hk;
#define HANDLE_(o, want_out) do { hk = con_of_handle(D64(o), &out); \
        if (hk != k || out != (want_out)) { st = STATUS_INVALID_HANDLE; goto answer; } \
        if (out) k->b = &k->sb[hbuf]; } while (0)
    switch (api) {
    case 512:                           /* OpenConsole: HandleType 1 input, 2 output */
        if (D32(8) == 1 && !k->has_in)
            st = STATUS_INVALID_HANDLE;
        else
            D64(24) = D32(8) == 1 ? H_IN(i) : H_OUT(i);
        break;
    case 513:                           /* GetConsoleInput */
    case 541:                           /* ReadConsole */
        HANDLE_(8, 0);
        if (try_pend(k, p)) {
            free(p);
            return 1;
        }
        p->next = 0;
        {
            struct pend **pp = &k->pends;
            while (*pp)
                pp = &(*pp)->next;
            *pp = p;
        }
        return 1;
    case 514: {                         /* WriteConsoleInput: records, AppendToEnd (else first) */
        HANDLE_(8, 0);
        uint32_t n = D32(128);
        int uni = D8(132) != 0;
        uint32_t cp = cp_of(p->pid, 0);
        uint32_t w = 0;
        for (; w < n && k->nrec < NREC; w++) {
            uint8_t r[20];
            if (cget(p, D64(120) + w * 20, r, 20))
                break;
            if (!uni && *(uint16_t *)r == 1)
                *(uint16_t *)(r + 14) = cell_char(cp, 0, *(uint16_t *)(r + 14));
            if (D8(133))
                memcpy(k->rec[k->nrec], r, 20);
            else {
                memmove(k->rec[w + 1], k->rec[w], (size_t)(k->nrec - (int)w) * 20);
                memcpy(k->rec[w], r, 20);
            }
            k->nrec++;
        }
        D32(128) = w;
        reply(p, STATUS_SUCCESS);
        free(p);
        serve(k);
        return 1;
    }
    case 515:                           /* ReadConsoleOutput: the region's cells, packed by its clipped width */
    case 516: {                         /* WriteConsoleOutput: packed by the asked width */
        HANDLE_(8, 1);
        int16_t r[4], asked[4];
        memcpy(r, p->m + MSG_DATA + 32, 8);
        memcpy(asked, r, 8);
        clip(k, r);
        int uni = D8(40) != 0;
        uint32_t cp = cp_of(p->pid, 1);
        int aw = asked[2] - asked[0] + 1, cw = r[2] - r[0] + 1;
        uint64_t ci = D64(24);
        for (int y = r[1]; aw > 0 && cw > 0 && y <= r[3]; y++)
            for (int x = r[0]; x <= r[2]; x++) {
                struct cell *e = &k->b->cells[y * k->b->w + x];
                if (api == 515) {
                    uint16_t v[2] = { uni ? e->ch : to_cp(cp, e->ch), e->attr };
                    cput(p, ci + (uint64_t)(((y - r[1]) * cw + (x - r[0])) * 4), v, 4);
                } else {
                    uint16_t v[2];
                    if (cget(p, ci + (uint64_t)(((y - asked[1]) * aw + (x - asked[0])) * 4), v, 4))
                        continue;
                    e->ch = cell_char(cp, uni, v[0]), e->attr = v[1];
                    dirty(k, x, y);
                }
            }
        memcpy(p->m + MSG_DATA + 32, r, 8);
        break;
    }
    case 517:                           /* ReadConsoleOutputString: CodeType 1 chars (code page), 2 Unicode, 3 attributes */
    case 518: {                         /* WriteConsoleOutputString */
        HANDLE_(8, 1);
        int x = DS16(16), y = DS16(18);
        uint32_t type = D32(20), n = D32(112), cp = cp_of(p->pid, 1), done_n = 0;
        uint32_t sz = type == 1 ? 1 : 2;
        uint64_t at = D64(104);
        if (x < 0 || y < 0 || x >= k->b->w || y >= k->b->h)
            n = 0;
        for (; done_n < n && y < k->b->h; done_n++) {
            struct cell *e = &k->b->cells[y * k->b->w + x];
            uint16_t v = 0;
            if (api == 517) {
                v = type == 3 ? e->attr : type == 2 ? e->ch : to_cp(cp, e->ch);
                cput(p, at + done_n * sz, &v, sz);
            } else {
                if (cget(p, at + done_n * sz, &v, sz))
                    break;
                if (type == 3)
                    e->attr = v;
                else
                    e->ch = cell_char(cp, type == 2, v);
                dirty(k, x, y);
            }
            if (++x >= k->b->w)
                x = 0, y++;
        }
        D32(112) = done_n;
        break;
    }
    case 519: {                         /* FillConsoleOutput: Code, NumCodes (in and out) */
        HANDLE_(8, 1);
        int x = DS16(16), y = DS16(18);
        uint32_t type = D32(20), n = D32(28), cp = cp_of(p->pid, 1), w = 0;
        uint16_t v = type == 1 ? cell_char(cp, 0, D8(24)) : D16(24);
        if (x < 0 || y < 0 || x >= k->b->w || y >= k->b->h)
            n = 0;
        for (; w < n && y < k->b->h; w++) {
            struct cell *e = &k->b->cells[y * k->b->w + x];
            if (type == 3)
                e->attr = v;
            else
                e->ch = v;
            dirty(k, x, y);
            if (++x >= k->b->w)
                x = 0, y++;
        }
        D32(28) = w;
        break;
    }
    case 520:                           /* GetMode */
    case 529:                           /* SetMode */
        hk = con_of_handle(D64(8), &out);
        if (hk != k) {
            st = STATUS_INVALID_HANDLE;
            break;
        }
        if (api == 520)
            D32(16) = out ? k->b->out_mode : k->in_mode;
        else if (out)
            k->b->out_mode = D32(16);
        else
            k->in_mode = D32(16);
        break;
    case 521:                           /* GetNumberOfFonts */
        D32(8) = 1;
        break;
    case 522:                           /* GetNumberOfInputEvents */
        HANDLE_(8, 0);
        D32(16) = (uint32_t)k->nrec;
        break;
    case 523:                           /* GetScreenBufferInfo */
        HANDLE_(8, 1);
    {   /* the size, the cursor, the window (where on the buffer, its size: the terminal's), the largest window */
        int ww = k->tw < k->b->w ? k->tw : k->b->w, wh = k->th < k->b->h ? k->th : k->b->h;
        DS16(16) = (int16_t)k->b->w, DS16(18) = (int16_t)k->b->h;
        DS16(20) = (int16_t)k->b->cx, DS16(22) = (int16_t)k->b->cy;
        DS16(24) = (int16_t)k->b->wx, DS16(26) = (int16_t)k->b->wy;
        D16(28) = k->b->attr;
        DS16(30) = (int16_t)ww, DS16(32) = (int16_t)wh;
        DS16(34) = (int16_t)ww, DS16(36) = (int16_t)wh;
    }
        break;
    case 524:                           /* GetCursorInfo */
        HANDLE_(8, 1);
        D32(16) = (uint32_t)k->b->cursize, D32(20) = (uint32_t)k->b->curvis;
        break;
    case 535:                           /* SetCursorInfo */
        HANDLE_(8, 1);
        if (D32(16) < 1 || D32(16) > 100)
            st = STATUS_INVALID_PARAMETER;
        else
            k->b->cursize = (int)D32(16), k->b->curvis = D32(20) != 0;
        break;
    case 525:                           /* GetMouseInfo */
        D32(8) = 2;
        break;
    case 526:                           /* GetFontInfo */
        D32(32) = 0;
        break;
    case 527:                           /* GetFontSize */
        DS16(20) = 8, DS16(22) = 16;
        break;
    case 528:                           /* GetCurrentFont */
        D32(20) = 0, DS16(24) = 8, DS16(26) = 16;
        break;
    case 530: {                         /* SetActiveScreenBuffer: shown, all drawn again (the terminal's size) */
        HANDLE_(8, 1);
        int was = k->shown;
        k->shown = hbuf;
        if (was != hbuf) {
            if (k->b->fit && (k->b->w != k->tw || k->b->h != k->th))
                buf_resize(k->b, k->tw, k->th);
            win_clamp(k, k->b);
            memset(k->dirty, 0, (size_t)k->tw * (size_t)k->th);
            k->ndirty = 0;
            dirty_all(k);
            k->px = -1, k->sgr = -1;
        }
        break;
    }
    case 552: {                         /* CreateScreenBuffer: a text one (a graphics one: refused), the window's size */
        int b = 1;
        while (b < NSB && k->sb[b].used)
            b++;
        struct sbuf *s0 = &k->sb[k->shown], *nb = &k->sb[b < NSB ? b : 0];
        if (D32(20) != 1 /* CONSOLE_TEXTMODE_BUFFER */ || b >= NSB) {
            st = D32(20) != 1 ? 0xC00000BBu /* STATUS_NOT_SUPPORTED */ : STATUS_NO_MEMORY;
            break;
        }
        nb->cells = malloc((size_t)s0->w * (size_t)s0->h * sizeof *nb->cells);
        if (!nb->cells) {
            st = STATUS_NO_MEMORY;
            break;
        }
        for (int j = 0; j < s0->w * s0->h; j++)
            nb->cells[j] = (struct cell){ ' ', 7 };
        nb->used = 1, nb->w = s0->w, nb->h = s0->h, nb->cx = nb->cy = 0, nb->curvis = 1, nb->cursize = 25;
        nb->fit = s0->fit, nb->wx = nb->wy = nb->lcx = nb->lcy = 0;
        nb->attr = 7, nb->out_mode = EN_PROCESSED_OUTPUT | EN_WRAP;
        D64(80) = H_OUTB(i, b);          /* (OutputHandle: after GraphicsBufferInfo (40: hMutex, lpBitMap in it), hMutex, lpBitMap) */
        break;
    }
    case 531:                           /* FlushInputBuffer */
        HANDLE_(8, 0);
        k->nrec = 0;
        events_set(k);
        break;
    case 532:                           /* GetLargestWindowSize: the terminal's */
        DS16(16) = (int16_t)k->tw, DS16(18) = (int16_t)k->th;
        break;
    case 533:                           /* SetScreenBufferSize: any (as conhost's, up to 32766 lines); the window, the
                                           terminal, on it (a buffer smaller than the terminal: the rest blank) */
        HANDLE_(8, 1);
        if (DS16(16) < 1 || DS16(18) < 1 || (int)DS16(16) * (int)DS16(18) > 32766 * 256) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        if (!buf_resize(k->b, DS16(16), DS16(18))) {
            st = STATUS_NO_MEMORY;
            break;
        }
        k->b->fit = 0;
        win_clamp(k, k->b);
        dirty_all(k);
        break;
    case 534:                           /* SetCursorPosition */
        HANDLE_(8, 1);
        if (DS16(16) < 0 || DS16(18) < 0 || DS16(16) >= k->b->w || DS16(18) >= k->b->h)
            st = STATUS_INVALID_PARAMETER;
        else
            k->b->cx = DS16(16), k->b->cy = DS16(18);
        break;
    case 536: {                         /* SetWindowInfo: Absolute, the rectangle (relative: added to the window's
                                           corners); where it starts taken (its size is the terminal's) */
        HANDLE_(8, 1);
        int16_t r[4];
        memcpy(r, p->m + MSG_DATA + 18, 8);
        if (!D8(16))
            r[0] = (int16_t)(r[0] + k->b->wx), r[1] = (int16_t)(r[1] + k->b->wy),
            r[2] = (int16_t)(r[2] + k->b->wx + k->tw - 1), r[3] = (int16_t)(r[3] + k->b->wy + k->th - 1);
        if (r[0] < 0 || r[1] < 0 || r[2] < r[0] || r[3] < r[1] || r[2] >= k->b->w || r[3] >= k->b->h) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        k->b->wx = r[0], k->b->wy = r[1];
        win_clamp(k, k->b);
        k->b->lcx = k->b->cx, k->b->lcy = k->b->cy;     /* (the cursor not followed until it moves) */
        dirty_all(k);
        break;
    }
    case 537: {                         /* ScrollScreenBuffer: the source filled, then pasted at the origin (clipped) */
        HANDLE_(8, 1);
        int16_t s[4], cl[4];
        memcpy(s, p->m + MSG_DATA + 16, 8);
        if (D32(32))
            memcpy(cl, p->m + MSG_DATA + 24, 8);
        else
            cl[0] = 0, cl[1] = 0, cl[2] = (int16_t)(k->b->w - 1), cl[3] = (int16_t)(k->b->h - 1);
        int ox = DS16(36) - s[0], oy = DS16(38) - s[1];
        clip(k, s);
        clip(k, cl);
        uint16_t fch = cell_char(cp_of(p->pid, 1), D8(44) != 0, D16(40)), fat = D16(42);
        if (s[0] > s[2] || s[1] > s[3])
            break;
        int sw = s[2] - s[0] + 1, sh = s[3] - s[1] + 1;
        struct cell *t = malloc((size_t)sw * (size_t)sh * sizeof *t);
        if (!t) {
            st = STATUS_NO_MEMORY;
            break;
        }
        for (int y = 0; y < sh; y++)
            memcpy(t + y * sw, k->b->cells + (s[1] + y) * k->b->w + s[0], (size_t)sw * sizeof *t);
        for (int y = s[1]; y <= s[3]; y++)
            for (int x = s[0]; x <= s[2]; x++)
                if (x >= cl[0] && x <= cl[2] && y >= cl[1] && y <= cl[3]) {
                    k->b->cells[y * k->b->w + x] = (struct cell){ fch, fat };
                    dirty(k, x, y);
                }
        for (int y = 0; y < sh; y++)
            for (int x = 0; x < sw; x++) {
                int dx = s[0] + x + ox, dy = s[1] + y + oy;
                if (dx >= cl[0] && dx <= cl[2] && dy >= cl[1] && dy <= cl[3] && dx >= 0 && dy >= 0 && dx < k->b->w &&
                    dy < k->b->h) {
                    k->b->cells[dy * k->b->w + dx] = t[y * sw + x];
                    dirty(k, dx, dy);
                }
            }
        free(t);
        break;
    }
    case 538:                           /* SetTextAttribute */
        HANDLE_(8, 1);
        k->b->attr = D16(16);
        break;
    case 542: {                         /* WriteConsole: the static buffer or the captured one */
        HANDLE_(8, 1);
        uint32_t n = D32(104);
        int uni = D8(113) != 0;
        uint8_t *b = malloc(n ? n : 1);
        uint16_t *w = malloc((n ? n : 1) * 2);
        if (!b || !w || (D8(112) ? (n > 80 ? -1 : (memcpy(b, p->m + MSG_DATA + 16, n), 0)) : cget(p, D64(96), b, n))) {
            free(b);
            free(w);
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        size_t nw = uni ? n / 2 : from_cp(cp_of(p->pid, 1), b, n, w);
        if (uni)
            memcpy(w, b, nw * 2);
        write_chars(k, w, nw);
        free(b);
        free(w);
        break;
    }
    case 543:                           /* DuplicateHandle: the same handle */
        hk = con_of_handle(D64(8), &out);
        if (hk != k)
            st = STATUS_INVALID_HANDLE;
        else
            D64(32) = D64(8);
        break;
    case 544:                           /* GetHandleInformation */
        D32(16) = 0;
        break;
    case 545:                           /* SetHandleInformation */
    case 546:                           /* CloseHandle: a made buffer's, not shown: gone (handles not counted) */
        hk = con_of_handle(D64(8), &out);
        if (hk != k)
            st = STATUS_INVALID_HANDLE;
        else if (api == 546 && out && hbuf && hbuf != k->shown) {
            free(k->sb[hbuf].cells);
            memset(&k->sb[hbuf], 0, sizeof k->sb[hbuf]);
        }
        break;
    case 547:                           /* VerifyIoHandle */
        hk = con_of_handle(D64(16), &out);
        D32(0) = hk == k;
        break;
    case 549:                           /* Free (FreeConsole): the process no longer its */
        for (int j = 0; j < NATT; j++)
            if (k->att[j].pid == p->pid && k->att[j].ev) {
                obj_put(k->att[j].ev);
                k->att[j].ev = 0;
            }
        break;
    case 550: {                         /* GetTitle: Length bytes of room */
        uint32_t room = D32(8), uni = D8(24);
        uint32_t n = 0;
        if (uni) {
            n = (uint32_t)k->ntitle * 2 < room ? (uint32_t)k->ntitle * 2 : room & ~1u;
            cput(p, D64(16), k->title, n);
            if (n + 2 <= room)
                cput(p, D64(16) + n, "\0", 2);
        } else {
            uint8_t b[256];
            for (int j = 0; j < k->ntitle; j++)
                b[j] = to_cp(cp_of(p->pid, 1), k->title[j]);
            n = (uint32_t)k->ntitle < room ? (uint32_t)k->ntitle : room;
            cput(p, D64(16), b, n);
            if (n + 1 <= room)
                cput(p, D64(16) + n, "", 1);
        }
        D32(8) = n;
        break;
    }
    case 551: {                         /* SetTitle: the terminal's (OSC 0) */
        uint32_t n = D32(8), uni = D8(24);
        uint8_t b[512];
        if (n > sizeof b)
            n = sizeof b;
        if (cget(p, D64(16), b, n)) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        if (uni) {
            k->ntitle = (int)(n / 2 < 255 ? n / 2 : 255);
            memcpy(k->title, b, (size_t)k->ntitle * 2);
        } else
            k->ntitle = (int)from_cp(cp_of(p->pid, 1), b, n < 255 ? n : 255, k->title);
        while (k->ntitle && !k->title[k->ntitle - 1])
            k->ntitle--;
        emit(k, "\033]0;", 4);
        for (int j = 0; j < k->ntitle; j++)
            if (k->title[j] >= 0x20)
                emit_utf8(k, k->title[j]);
        emit(k, "\a", 1);
        break;
    }
    case 563:                           /* GetDisplayMode: windowed */
        D32(8) = 0;
        break;
    case 556:                           /* ShowCursor (the mouse's): no mouse cursor here */
        D32(20) = D32(16) ? 0 : -1;
        break;
    case 555: case 557: case 539: case 540: case 577: case 578: case 579: case 590:
        break;                          /* SetCursor, MenuControl, SetFont, SetIcon, SetKeyShortcuts, SetMenuClose,
                                           NotifyLastClose, SetNlsMode: nothing to do */
    case 566:                           /* GetAliasesLength: none */
        D32(24) = 0;
        break;
    case 567:                           /* GetAliasExesLength, GetCommandHistoryLength: none */
    case 572:
        D32(8) = 0;
        break;
    case 565:                           /* GetAlias: none */
        st = STATUS_UNSUCCESSFUL;
        break;
    case 564: case 570: case 571: case 574:     /* AddAlias, ExpungeCommandHistory, SetNumberOfCommands, Mode */
        break;
    case 580:                           /* GenerateCtrlEvent: CtrlEvent (C 0, Break 1) to the process group
                                           ProcessGroupId (0: all the console's processes) */
        if (D32(8) > 1) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        ctrl_event(k, D32(8), D32(12) ? (int)(D32(12) >> 2) : 0);
        break;
    case 582:                           /* GetConsoleWindow: none (a terminal's) */
        D64(8) = 0;
        break;
    case 595:                           /* GetSelectionInfo: no selection */
        memset(p->m + MSG_DATA + 8, 0, 24);
        break;
    case 596: {                         /* GetProcessList: ProcessCount room in, needed out */
        uint32_t room = D32(8), n = 0;
        for (int j = 0; j < NATT; j++)
            if (k->att[j].pid) {
                uint32_t id = (uint32_t)NT_ID(k->att[j].pid);
                if (n < room)
                    cput(p, D64(16) + n * 4, &id, 4);
                n++;
            }
        D32(8) = n;
        break;
    }
    default:
        if (verbose)
            fprintf(stderr, "not: console call %u not implemented\n", api);
        st = STATUS_NOT_IMPLEMENTED;
    }
answer:
    render(k);
    reply(p, st);
    free(p);
    return 1;
#undef HANDLE_
}

/* SIGUSR2's dump (not.c, ticket 0127): each console's processes, modes, input and the calls it holds */
void con_dump(void)
{
    for (int i = 0; i < NCON; i++) {
        struct con *k = &cons[i];
        if (!k->used)
            continue;
        fprintf(stderr, "not: dump: console %d: fd %d, in mode %#x, %d records, %d typed, line %d, %d bytes unmade, "
                        "%zu out, hung %d, shown %d, terminal %dx%d\n", i, k->fd, k->in_mode, k->nrec, k->nready,
                k->nline, k->nib, k->nout + k->nbl, k->hung, k->shown, k->tw, k->th);
        for (int j = 0; j < NATT; j++)
            if (k->att[j].pid)
                fprintf(stderr, "not: dump:   process %d%s\n", k->att[j].pid, pid_gone(k->att[j].pid) ? " (gone)" : "");
        for (struct pend *p = k->pends; p; p = p->next)
            fprintf(stderr, "not: dump:   held: api %u of %d\n", p->api, p->pid);
        struct sbuf *b = &k->sb[k->shown];
        fprintf(stderr, "not: dump:   shown buffer %dx%d fit %d window %d,%d cursor %d,%d (drawn at %d,%d) dirty %d, "
                        "terminal cursor %d,%d shown %d\n", b->w, b->h, b->fit, b->wx, b->wy, b->cx, b->cy, b->lcx,
                b->lcy, k->ndirty, k->px, k->py, k->shown_vis);
        for (int y = 0; b->cells && y < b->h && y < 100; y++) {
            char l[81];
            int n = 0, any = 0;
            for (int x = 0; x < b->w && x < 80; x++) {
                uint16_t ch = b->cells[y * b->w + x].ch;
                l[n++] = ch >= 32 && ch < 127 ? (char)ch : ch ? '?' : ' ';
                any |= ch && ch != ' ';
            }
            while (n && l[n - 1] == ' ')
                n--;
            l[n] = 0;
            if (any)
                fprintf(stderr, "not: dump:   row %d: %s\n", y, l);
        }
    }
}

/* NOT's win32k (ticket 0103): fonts a program brings (AddFontResource, AddFontMemResourceEx) are parsed
   and drawn outside NOT. stb_truetype trusts the files it reads; ReactOS's own faces (nt_font.c) are the
   system's, but a program's may be anything, a web page's font among them. So those are read by a helper:
   NOT forked, every descriptor closed but its pipe to NOT, its memory an arena taken before it seals
   itself in seccomp's strict mode (read, write, exit: no file, no socket, no memory call, no other
   process). What it answers (a face's metrics, a glyph's advance and coverage) NOT checks as it would a
   client's: sizes bounded, nothing trusted to point anywhere. A helper that dies or takes longer than
   FONTD_WAIT is killed; the faces it held draw as missing (font_realize falls back) and a new one is
   forked for the next font.

   Frames, both ways: u32 length, then that many bytes. Requests: u32 op, u32 face, then
     FD_LOAD  u32 index, the file's bytes            -> u32 ok, struct fontd_info
     FD_GLYPH f32 scale, u32 ch, u32 symbol          -> i32 advance, w, h, x, y, then w * h bytes
     FD_INDEX u32 ch, u32 symbol                     -> i32 glyph index (0: none)
     FD_FREE                                          -> (no answer) */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "nt_font.h"

/* ---- the helper's memory: an arena (no memory calls once sealed) ---- */

#define ARENA (512u << 20)              /* (reserved, not committed: pages come as touched) */
struct blk { size_t size; struct blk *next; };         /* (size: the whole block's, header included) */
static unsigned char *arena;
static size_t arena_top;
static struct blk *free_list;           /* (by address: neighbours merged) */

static void *a_alloc(size_t n)
{
    n = (n + sizeof(struct blk) + 15) & ~(size_t)15;
    for (struct blk **p = &free_list; *p; p = &(*p)->next)
        if ((*p)->size >= n) {
            struct blk *b = *p;
            if (b->size - n >= 64) {    /* (the rest stays free) */
                struct blk *r = (struct blk *)((unsigned char *)b + n);
                r->size = b->size - n, r->next = b->next;
                b->size = n;
                *p = r;
            } else
                *p = b->next;
            return b + 1;
        }
    if (n > ARENA - arena_top)
        return 0;
    struct blk *b = (struct blk *)(arena + arena_top);
    arena_top += n;
    b->size = n;
    return b + 1;
}

static void a_free(void *v)
{
    if (!v)
        return;
    struct blk *b = (struct blk *)v - 1, **p = &free_list;
    while (*p && *p < b)
        p = &(*p)->next;
    b->next = *p;
    *p = b;
    if (b->next && (unsigned char *)b + b->size == (unsigned char *)b->next) {
        b->size += b->next->size;
        b->next = b->next->next;
    }
    struct blk *prev = 0;               /* (and with the one before) */
    for (struct blk *q = free_list; q && q != b; q = q->next)
        prev = q;
    if (prev && (unsigned char *)prev + prev->size == (unsigned char *)b) {
        prev->size += b->size;
        prev->next = b->next;
    }
}

#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#define STBTT_malloc(x, u) ((void)(u), a_alloc(x))
#define STBTT_free(x, u) ((void)(u), a_free(x))
#include "stb_truetype.h"

/* ---- frames ---- */

static int full(int fd, void *b, size_t n, int wr)
{
    unsigned char *p = b;
    while (n) {
        ssize_t r = wr ? write(fd, p, n) : read(fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        p += r, n -= (size_t)r;
    }
    return 0;
}

/* ---- the helper ---- */

#define HFACES 256
static struct hface { int used; unsigned char *data; stbtt_fontinfo info; } hf[HFACES];
static unsigned char hbuf[64 << 10];    /* (a glyph's answer; bigger coverage is cut) */

static unsigned short hbe16(const unsigned char *p) { return (unsigned short)(p[0] << 8 | p[1]); }

static int tables_fit(const unsigned char *d, size_t len, unsigned start)
{                                       /* (the table directory inside the file: what stb_truetype reads blind) */
    if ((size_t)start + 12 > len)
        return 0;
    unsigned nt = hbe16(d + start + 4);
    if ((size_t)start + 12 + 16u * nt > len)
        return 0;
    for (unsigned i = 0; i < nt; i++) {
        const unsigned char *e = d + start + 12 + 16 * i;
        uint32_t off = (uint32_t)e[8] << 24 | (uint32_t)e[9] << 16 | (uint32_t)e[10] << 8 | e[11];
        uint32_t n = (uint32_t)e[12] << 24 | (uint32_t)e[13] << 16 | (uint32_t)e[14] << 8 | e[15];
        if ((size_t)off + n > len)
            return 0;
    }
    return 1;
}

/* name ID id (Windows' Unicode, US English first) into out (UTF-16, 0-ended) */
static void hname(const unsigned char *d, size_t len, unsigned start, int id, uint16_t *out, int max)
{
    out[0] = 0;
    unsigned nt = (unsigned)stbtt__find_table((unsigned char *)d, start, "name");
    if (!nt || (size_t)nt + 6 > len)
        return;
    unsigned count = hbe16(d + nt + 2), strs = nt + hbe16(d + nt + 4);
    int best = -1, rank = 0;
    for (unsigned i = 0; i < count && (size_t)nt + 6 + 12 * (i + 1) <= len; i++) {
        const unsigned char *r = d + nt + 6 + 12 * i;
        int plat = hbe16(r), enc = hbe16(r + 2), lang = hbe16(r + 4);
        if (hbe16(r + 6) != id)
            continue;
        int k = plat == 3 && (enc == 1 || enc == 0 || enc == 10) ? (lang == 0x409 ? 3 : 2) : plat == 1 && enc == 0 ? 1 : 0;
        if (k > rank)
            rank = k, best = (int)i;
    }
    if (best < 0)
        return;
    const unsigned char *r = d + nt + 6 + 12 * best;
    size_t off = (size_t)strs + hbe16(r + 10), n = hbe16(r + 8);
    if (off + n > len)
        return;
    int o = 0;
    if (rank >= 2)
        for (size_t i = 0; i + 1 < n && o < max - 1; i += 2)
            out[o++] = hbe16(d + off + i);
    else
        for (size_t i = 0; i < n && o < max - 1; i++)
            out[o++] = d[off + i] < 128 ? d[off + i] : '?';
    out[o] = 0;
}

static int hglyph_index(stbtt_fontinfo *in, uint32_t ch, int symbol, int stand_in)
{
    if (ch & FONT_GLYPH_INDEX)
        return (int)(ch & 0xFFFF) < in->numGlyphs ? (int)(ch & 0xFFFF) : 0;
    int gi = stbtt_FindGlyphIndex(in, (int)ch);
    if (!gi && symbol)
        gi = stbtt_FindGlyphIndex(in, (int)(0xF000 | (ch & 0xFF)));
    if (!gi && stand_in && ch != ' ')
        gi = stbtt_FindGlyphIndex(in, '?');
    return gi;
}

static void helper(int fd)
{
    uint32_t len;
    while (!full(fd, &len, 4, 0)) {
        if (len < 8 || len > (64u << 20) + 64)
            break;
        uint32_t *q = a_alloc(len);
        if (!q || full(fd, q, len, 0))
            break;
        uint32_t op = q[0], id = q[1];
        struct hface *f = id < HFACES ? &hf[id] : 0;
        if (op == FD_LOAD && f && len >= 12) {
            struct { uint32_t len, ok; struct fontd_info i; } a = { sizeof a - 4, 0, { 0 } };
            if (f->used)
                a_free(f->data);
            f->used = 0;
            size_t n = len - 12;
            f->data = a_alloc(n);
            int start = -1;
            if (f->data) {
                memcpy(f->data, (unsigned char *)q + 12, n);
                int nf = n >= 12 ? stbtt_GetNumberOfFonts(f->data) : 0;
                a.i.faces = nf > 0 && nf < 256 ? nf : 0;
                if (n >= 12 && memcmp(f->data, "ttcf", 4) == 0 && (size_t)12 + 4 * (q[2] + 1) > n)
                    a.i.faces = 0;
                if (a.i.faces && q[2] < (uint32_t)a.i.faces)
                    start = stbtt_GetFontOffsetForIndex(f->data, (int)q[2]);
            }
            if (start >= 0 && tables_fit(f->data, n, (unsigned)start) && stbtt_InitFont(&f->info, f->data, start)) {
                const unsigned char *d = f->data;
                struct fontd_info *i = &a.i;
                i->fontstart = (uint32_t)start;
                i->em = hbe16(d + f->info.head + 18);
                int asc, desc, gap, x0, y0, x1, y1;
                stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
                stbtt_GetFontBoundingBox(&f->info, &x0, &y0, &x1, &y1);
                i->win_ascent = asc, i->win_descent = -desc, i->line_gap = gap;
                i->max_width = x1 - x0, i->avg_width = i->em / 2;
                unsigned os2 = (unsigned)stbtt__find_table((unsigned char *)d, (unsigned)start, "OS/2");
                if (os2 && (size_t)os2 + 78 <= n) {
                    i->avg_width = (short)hbe16(d + os2 + 2);
                    i->win_ascent = hbe16(d + os2 + 74), i->win_descent = hbe16(d + os2 + 76);
                    i->line_gap = asc - desc + gap - (i->win_ascent + i->win_descent);
                    unsigned sel = hbe16(d + os2 + 62);
                    i->italic = sel & 1, i->bold = (sel >> 5) & 1;
                    i->weight = hbe16(d + os2 + 4);
                    i->ff = d[os2 + 30];        /* (sFamilyClass' class: its high byte) */
                } else {
                    unsigned mac = hbe16(d + f->info.head + 44);
                    i->bold = mac & 1, i->italic = (mac >> 1) & 1;
                }
                unsigned post = (unsigned)stbtt__find_table((unsigned char *)d, (unsigned)start, "post");
                i->fixed = post && (size_t)post + 16 <= n && (d[post + 12] | d[post + 13] | d[post + 14] | d[post + 15]);
                i->symbol = !stbtt_FindGlyphIndex(&f->info, 'A') && stbtt_FindGlyphIndex(&f->info, 0xF041);
                hname(d, n, (unsigned)start, 1, i->family, 32);
                hname(d, n, (unsigned)start, 2, i->style, 32);
                a.ok = i->em > 0 && i->family[0];
                f->used = a.ok;
            }
            if (!f->used) {
                a_free(f->data);
                f->data = 0;
            }
            if (full(fd, &a, sizeof a, 1))
                break;
        } else if (op == FD_GLYPH && f && f->used && len >= 20) {
            float scale;
            memcpy(&scale, &q[2], 4);
            int32_t *a = (int32_t *)hbuf;
            memset(a, 0, 24);
            if (scale > 0 && scale < 64) {
                int gi = hglyph_index(&f->info, q[3], (int)q[4], 1), adv, lsb, x0, y0, x1, y1;
                stbtt_GetGlyphHMetrics(&f->info, gi, &adv, &lsb);
                a[1] = (int32_t)(adv * scale + (adv < 0 ? -0.5f : 0.5f));
                stbtt_GetGlyphBitmapBox(&f->info, gi, scale, scale, &x0, &y0, &x1, &y1);
                if (x1 > x0 && y1 > y0 && (size_t)(x1 - x0) * (size_t)(y1 - y0) <= sizeof hbuf - 24) {
                    a[2] = x1 - x0, a[3] = y1 - y0, a[4] = x0, a[5] = y0;
                    stbtt_MakeGlyphBitmap(&f->info, hbuf + 24, a[2], a[3], a[2], scale, scale, gi);
                }
            }
            a[0] = 20 + a[2] * a[3];
            if (full(fd, hbuf, 4 + (size_t)a[0], 1))
                break;
        } else if (op == FD_INDEX && f && f->used && len >= 16) {
            int32_t a[2] = { 4, hglyph_index(&f->info, q[2], (int)q[3], 0) };
            if (full(fd, a, 8, 1))
                break;
        } else if (op == FD_FREE && f) {
            if (f->used)
                a_free(f->data);
            f->used = 0, f->data = 0;
        } else if (op != FD_FREE) {     /* (a request it cannot answer: an empty frame) */
            uint32_t z = 0;
            if (full(fd, &z, 4, 1))
                break;
        }
        a_free(q);
    }
    syscall(SYS_exit, 0);
}

/* ---- NOT's side ---- */

#define FONTD_WAIT 3000                 /* ms an answer may take */
static unsigned char ids[HFACES];       /* (the helper's face slots in use) */
static int dfd = -1, dpid;
static unsigned dgen;                   /* (a helper's generation: faces of a dead one are gone) */

static void fontd_kill(const char *why)
{
    if (dpid > 0) {
        fprintf(stderr, "not: font helper %d: %s: its fonts are gone\n", dpid, why);
        kill(dpid, SIGKILL);
        waitpid(dpid, 0, 0);
    }
    if (dfd >= 0)
        close(dfd);
    dfd = -1, dpid = 0;
    dgen++;
    memset(ids, 0, sizeof ids);
}

static int fontd_start(void)
{
    if (dfd >= 0)
        return 0;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv))
        return -1;
    pid_t p = fork();
    if (p < 0) {
        close(sv[0]), close(sv[1]);
        return -1;
    }
    if (!p) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        sigset_t all;
        sigfillset(&all);
        sigprocmask(SIG_BLOCK, &all, 0);
        if (dup2(sv[1], 3) < 0)
            _exit(1);
        struct rlimit rl;
        int top = getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 65536 ? (int)rl.rlim_cur : 65536;
        for (int i = 0; i < top; i++)
            if (i != 3)
                close(i);
        fcntl(3, F_SETFD, 0);
        arena = mmap(0, ARENA, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (arena == MAP_FAILED)
            _exit(1);
        arena_top = 0, free_list = 0;
        memset(hf, 0, sizeof hf);
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_STRICT, 0, 0, 0))
            _exit(1);                   /* (never unsealed: no helper rather than an open one) */
        helper(3);
    }
    close(sv[1]);
    dfd = sv[0], dpid = p;
    return 0;
}

static int fontd_wait_read(void *b, size_t n)
{
    unsigned char *p = b;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (n) {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        long left = FONTD_WAIT - ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
        struct pollfd pf = { dfd, POLLIN, 0 };
        if (left <= 0 || poll(&pf, 1, (int)left) <= 0)
            return -1;
        ssize_t r = read(dfd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        p += r, n -= (size_t)r;
    }
    return 0;
}

static int fontd_send(const uint32_t *h, size_t hn, const void *data, size_t n)
{
    uint32_t len = (uint32_t)(hn * 4 + n);
    if (fontd_start() || full(dfd, &len, 4, 1) || full(dfd, (void *)h, hn * 4, 1) || (n && full(dfd, (void *)data, n, 1))) {
        fontd_kill("not reachable");
        return -1;
    }
    return 0;
}

static int fontd_answer(void *b, uint32_t want)
{
    uint32_t len;
    if (fontd_wait_read(&len, 4) || len != want || fontd_wait_read(b, want)) {
        fontd_kill("no answer, or a wrong one");
        return -1;
    }
    return 0;
}


/* a face of a font file's bytes: its slot (*gen the helper's generation), or -1 */
int fontd_load(const uint8_t *data, size_t n, int index, struct fontd_info *info, unsigned *gen)
{
    if (n < 12 || n > (64u << 20))
        return -1;
    int id = 0;
    while (id < HFACES && ids[id])
        id++;
    if (id == HFACES)
        return -1;
    uint32_t h[3] = { FD_LOAD, (uint32_t)id, (uint32_t)index };
    struct { uint32_t ok; struct fontd_info i; } a;
    if (fontd_send(h, 3, data, n) || fontd_answer(&a, sizeof a))
        return -1;
    if (!a.ok)
        return -1;
    a.i.family[31] = a.i.style[31] = 0;
    if (a.i.em <= 0 || a.i.em > 16384 || a.i.win_ascent < 0 || a.i.win_descent < 0 || a.i.win_ascent > 65535 ||
        a.i.win_descent > 65535 || a.i.win_ascent + a.i.win_descent <= 0 || a.i.fontstart > n - 12 || a.i.faces < 1) {
        uint32_t fr[2] = { FD_FREE, (uint32_t)id };
        fontd_send(fr, 2, 0, 0);
        return -1;
    }
    if (a.i.line_gap < 0 || a.i.line_gap > 65535)
        a.i.line_gap = 0;
    if (a.i.avg_width <= 0 || a.i.avg_width > 65535)
        a.i.avg_width = a.i.em / 2;
    if (a.i.max_width <= 0 || a.i.max_width > 65535)
        a.i.max_width = a.i.em;
    *info = a.i;
    ids[id] = 1;
    *gen = dgen;
    return id;
}

void fontd_free(int id, unsigned gen)
{
    if (gen != dgen || id < 0 || id >= HFACES || !ids[id])
        return;                         /* (a dead helper's: its slots were freed with it) */
    ids[id] = 0;
    if (dfd < 0)
        return;
    uint32_t h[2] = { FD_FREE, (uint32_t)id };
    fontd_send(h, 2, 0, 0);
}

int fontd_alive(unsigned gen)
{
    return gen == dgen && dfd >= 0;     /* (its helper gone: so is the face) */
}

/* a glyph's advance and coverage (malloc'd, w * h; 0: none); -1: the face is gone */
int fontd_glyph(int id, unsigned gen, float scale, uint32_t ch, int symbol, int *adv, int *w, int *h, int *x, int *y,
                uint8_t **bits)
{
    *bits = 0;
    if (!fontd_alive(gen))
        return -1;
    uint32_t q[5] = { FD_GLYPH, (uint32_t)id, 0, ch, (uint32_t)symbol };
    memcpy(&q[2], &scale, 4);
    uint32_t len;
    int32_t a[5];
    if (fontd_send(q, 5, 0, 0))
        return -1;
    if (fontd_wait_read(&len, 4) || len < 20 || len > 20 + sizeof hbuf || fontd_wait_read(a, 20)) {
        fontd_kill("no glyph answer");
        return -1;
    }
    if (a[0] < -8192 || a[0] > 8192 || a[1] < 0 || a[2] < 0 || a[1] > 4096 || a[2] > 4096 ||
        (uint32_t)a[1] * (uint32_t)a[2] != len - 20 || a[3] < -8192 || a[3] > 8192 || a[4] < -8192 || a[4] > 8192) {
        fontd_kill("a glyph out of bounds");
        return -1;
    }
    *adv = a[0], *w = a[1], *h = a[2], *x = a[3], *y = a[4];
    if (len > 20) {
        *bits = malloc(len - 20);
        if (!*bits || fontd_wait_read(*bits, len - 20)) {
            free(*bits);
            *bits = 0;
            fontd_kill("glyph bits short");
            return -1;
        }
    }
    return 0;
}

int fontd_index(int id, unsigned gen, uint32_t ch, int symbol)
{
    if (!fontd_alive(gen))
        return 0;
    uint32_t q[4] = { FD_INDEX, (uint32_t)id, ch, (uint32_t)symbol };
    int32_t gi;
    if (fontd_send(q, 4, 0, 0) || fontd_answer(&gi, 4))
        return 0;
    return gi > 0 && gi < 65536 ? gi : 0;
}

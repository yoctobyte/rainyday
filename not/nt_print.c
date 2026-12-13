/* Printed documents (ticket 0137): a printer DC's pages, each a bitmap, as one PDF.
   Each page is one RGB image filling a page the paper's size (the pixels over the dots an inch, in points). The
   image is in PDF's own RunLengthDecode filter: no compression library, and a printed page is mostly runs of
   white (a blank A4 page at 300 dpi: 26 MB of pixels, 400 KB of runs). Pages are encoded as they end, so a
   document keeps no page's pixels. NOT_PRINT_FORMAT picks the format: pdf (the default, and the only one yet). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nt_print.h"

struct page {
    uint8_t *img;                       /* the image's bytes, RunLengthDecode's */
    size_t n;
};

struct prdoc {
    int32_t w, h, dpi;
    struct page *pages;
    int npages, cap;
};

struct prdoc *prdoc_new(int32_t w, int32_t h, int32_t dpi)
{
    struct prdoc *d = w > 0 && h > 0 && dpi > 0 ? calloc(1, sizeof *d) : 0;
    if (d)
        d->w = w, d->h = h, d->dpi = dpi;
    return d;
}

int prdoc_pages(const struct prdoc *d)
{
    return d ? d->npages : 0;
}

/* RunLengthDecode: a length byte 0..127 then that many + 1 bytes as they are; 129..255 then one byte repeated
   257 - length times; 128 the end */
struct rle {
    uint8_t *p;
    size_t n, cap;
    uint8_t lit[128];
    int nlit;
};

static int rle_put(struct rle *r, const uint8_t *b, size_t n)
{
    if (r->n + n > r->cap) {
        size_t c = r->cap ? r->cap * 2 : 65536;
        while (c < r->n + n)
            c *= 2;
        uint8_t *q = realloc(r->p, c);
        if (!q)
            return -1;
        r->p = q, r->cap = c;
    }
    memcpy(r->p + r->n, b, n);
    r->n += n;
    return 0;
}

static int rle_flush(struct rle *r)
{
    if (!r->nlit)
        return 0;
    uint8_t l = (uint8_t)(r->nlit - 1);
    int e = rle_put(r, &l, 1) || rle_put(r, r->lit, (size_t)r->nlit);
    r->nlit = 0;
    return e ? -1 : 0;
}

static int rle_encode(struct rle *r, const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t run = 1;
        while (i + run < n && run < 128 && s[i + run] == s[i])
            run++;
        if (run >= 3) {                 /* (a run of 3 or more: 2 bytes) */
            uint8_t b[2] = { (uint8_t)(257 - run), s[i] };
            if (rle_flush(r) || rle_put(r, b, 2))
                return -1;
            i += run;
            continue;
        }
        r->lit[r->nlit++] = s[i++];
        if (r->nlit == 128 && rle_flush(r))
            return -1;
    }
    return 0;
}

int prdoc_page(struct prdoc *d, const uint32_t *px)
{
    if (!d || !px)
        return -1;
    if (d->npages == d->cap) {
        int c = d->cap ? d->cap * 2 : 8;
        struct page *q = realloc(d->pages, (size_t)c * sizeof *q);
        if (!q)
            return -1;
        d->pages = q, d->cap = c;
    }
    struct rle r = { 0 };
    uint8_t *row = malloc((size_t)d->w * 3);
    int e = !row;
    for (int32_t y = 0; y < d->h && !e; y++) {         /* (rows run on into each other: runs of white cross them) */
        const uint32_t *s = px + (size_t)y * (size_t)d->w;
        for (int32_t x = 0; x < d->w; x++)
            row[x * 3] = (uint8_t)(s[x] >> 16), row[x * 3 + 1] = (uint8_t)(s[x] >> 8), row[x * 3 + 2] = (uint8_t)s[x];
        e = rle_encode(&r, row, (size_t)d->w * 3) != 0;
    }
    uint8_t end = 128;
    e = e || rle_flush(&r) || rle_put(&r, &end, 1);
    free(row);
    if (e) {
        free(r.p);
        return -1;
    }
    d->pages[d->npages].img = r.p;
    d->pages[d->npages].n = r.n;
    d->npages++;
    return 0;
}

/* the PDF: 1 the catalog, 2 the page tree, then three objects a page (the page, its contents, its image) */
int prdoc_finish(struct prdoc *d, const char *path)
{
    if (!d || !d->npages)
        return -1;
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    int nobj = 2 + 3 * d->npages;
    long *off = calloc((size_t)nobj + 1, sizeof *off);
    if (!off) {
        fclose(f);
        return -1;
    }
    double pw = d->w * 72.0 / d->dpi, ph = d->h * 72.0 / d->dpi;
    fputs("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n", f);
    off[1] = ftell(f);
    fputs("1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n", f);
    off[2] = ftell(f);
    fprintf(f, "2 0 obj\n<< /Type /Pages /Count %d /Kids [", d->npages);
    for (int i = 0; i < d->npages; i++)
        fprintf(f, " %d 0 R", 3 + 3 * i);
    fputs(" ] >>\nendobj\n", f);
    for (int i = 0; i < d->npages; i++) {
        int pg = 3 + 3 * i, ct = pg + 1, im = pg + 2;
        char content[128];
        int cn = snprintf(content, sizeof content, "q %.2f 0 0 %.2f 0 0 cm /P Do Q\n", pw, ph);
        off[pg] = ftell(f);
        fprintf(f, "%d 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %.2f %.2f] /Contents %d 0 R"
                   " /Resources << /XObject << /P %d 0 R >> >> >>\nendobj\n", pg, pw, ph, ct, im);
        off[ct] = ftell(f);
        fprintf(f, "%d 0 obj\n<< /Length %d >>\nstream\n%sendstream\nendobj\n", ct, cn, content);
        off[im] = ftell(f);
        fprintf(f, "%d 0 obj\n<< /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceRGB"
                   " /BitsPerComponent 8 /Filter /RunLengthDecode /Length %zu >>\nstream\n",
                im, (int)d->w, (int)d->h, d->pages[i].n);
        fwrite(d->pages[i].img, 1, d->pages[i].n, f);
        fputs("\nendstream\nendobj\n", f);
    }
    long xref = ftell(f);
    fprintf(f, "xref\n0 %d\n0000000000 65535 f \n", nobj + 1);
    for (int i = 1; i <= nobj; i++)
        fprintf(f, "%010ld 00000 n \n", off[i]);
    fprintf(f, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%ld\n%%%%EOF\n", nobj + 1, xref);
    free(off);
    return fclose(f) ? -1 : 0;
}

void prdoc_free(struct prdoc *d)
{
    if (!d)
        return;
    for (int i = 0; i < d->npages; i++)
        free(d->pages[i].img);
    free(d->pages);
    free(d);
}

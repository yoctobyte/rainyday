/* Printed documents (ticket 0137): a printer DC's pages, each a bitmap, as one PDF.
   Each page is one RGB image filling a page the paper's size (the pixels over the dots an inch, in points). The
   image is Flate-compressed (0143: NOT's own deflate, nt_deflate.c, NOT links no zlib) after PNG row filters
   (PDF's /Predictor 15); 0137's RunLengthDecode made a blank A4 page at 300 dpi 400 KB. Pages are encoded as
   they end, so a document keeps no page's pixels. NOT_PRINT_FORMAT picks the format: pdf (the default, and the only one yet). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nt_print.h"
#include "nt_deflate.h"

struct page {
    uint8_t *img;                       /* the image's bytes: a zlib stream of PNG-filtered rows */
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

/* a row's PNG filter (PDF's /Predictor 15: each row says its own): None, Sub, Up or Paeth, whichever leaves the
   smallest sum of bytes taken as signed (PNG's own heuristic); out[0] the filter, then the row */
static void png_row(const uint8_t *row, const uint8_t *up, size_t n, uint8_t *out, uint8_t *tmp)
{
    long best = -1;
    for (int f = 0; f < 5; f++) {
        if (f == 3)                     /* (Average: seldom the best for printed pages) */
            continue;
        long sum = 0;
        for (size_t i = 0; i < n; i++) {
            int a = i >= 3 ? row[i - 3] : 0, b = up[i], c = i >= 3 ? up[i - 3] : 0, v = row[i];
            if (f == 1)
                v -= a;
            else if (f == 2)
                v -= b;
            else if (f == 4) {
                int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                v -= pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            tmp[i] = (uint8_t)v;
            sum += (int8_t)tmp[i] < 0 ? -(int8_t)tmp[i] : (int8_t)tmp[i];
        }
        if (best < 0 || sum < best) {
            best = sum;
            out[0] = (uint8_t)f;
            memcpy(out + 1, tmp, n);
        }
    }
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
    size_t n = (size_t)d->w * 3;
    uint8_t *row = malloc(n), *up = calloc(1, n), *out = malloc(n + 1), *tmp = malloc(n);
    struct zdef *z = zdef_new();
    int e = !row || !up || !out || !tmp || !z;
    for (int32_t y = 0; y < d->h && !e; y++) {
        const uint32_t *s = px + (size_t)y * (size_t)d->w;
        for (int32_t x = 0; x < d->w; x++)
            row[x * 3] = (uint8_t)(s[x] >> 16), row[x * 3 + 1] = (uint8_t)(s[x] >> 8), row[x * 3 + 2] = (uint8_t)s[x];
        png_row(row, up, n, out, tmp);
        e = zdef_write(z, out, n + 1) != 0;
        uint8_t *t = up;
        up = row, row = t;
    }
    uint8_t *img = 0;
    size_t in = 0;
    e = e || zdef_end(z, &img, &in) != 0;
    free(row), free(up), free(out), free(tmp);
    zdef_free(z);
    if (e)
        return -1;
    d->pages[d->npages].img = img;
    d->pages[d->npages].n = in;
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
                   " /BitsPerComponent 8 /Filter /FlateDecode /DecodeParms << /Predictor 15 /Colors 3"
                   " /BitsPerComponent 8 /Columns %d >> /Length %zu >>\nstream\n",
                im, (int)d->w, (int)d->h, (int)d->w, d->pages[i].n);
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

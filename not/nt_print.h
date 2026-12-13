/* nt_print.c: printed documents (ticket 0137). A printer DC's pages (NOT's bitmaps, 0x00RRGGBB) become one
   document in the format NOT prints in (NOT_PRINT_FORMAT; pdf, the only one yet). nt_gdi.c's printer DCs make
   them; gdi32's EndDoc sends the file to the spooler's job. */
#ifndef NT_PRINT_H
#define NT_PRINT_H
#include <stdint.h>

struct prdoc;
struct prdoc *prdoc_new(int32_t w, int32_t h, int32_t dpi);    /* (a page's pixels and the dots an inch) */
int prdoc_page(struct prdoc *d, const uint32_t *px);            /* a page added (w x h pixels); 0: done */
int prdoc_finish(struct prdoc *d, const char *path);            /* the document written to path; 0: done */
int prdoc_pages(const struct prdoc *d);
void prdoc_free(struct prdoc *d);
#endif

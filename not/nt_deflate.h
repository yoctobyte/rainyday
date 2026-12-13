/* nt_deflate.c: NOT's own deflate encoder (ticket 0143), zlib's format (RFC 1950 around RFC 1951), for printed
   PDFs' /FlateDecode streams: NOT links no zlib (PXX links its own objects only). Input comes in pieces; the
   window is 32 KiB, so memory stays small whatever the input's size. */
#ifndef NT_DEFLATE_H
#define NT_DEFLATE_H
#include <stddef.h>
#include <stdint.h>
struct zdef;
struct zdef *zdef_new(void);
int zdef_write(struct zdef *z, const uint8_t *p, size_t n);   /* more input; 0: taken */
int zdef_end(struct zdef *z, uint8_t **out, size_t *n);       /* the stream (malloc'd, the caller's); 0: done */
void zdef_free(struct zdef *z);                               /* (after zdef_end too) */
#endif

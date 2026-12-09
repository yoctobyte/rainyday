/* rectangle sets: GDI regions as disjoint rectangles in bands (top to bottom, left to right), as win32k keeps
   them. Pure: no handles, no processes */
#ifndef NT_RGN_H
#define NT_RGN_H
#include <stdint.h>

struct rset {
    int n, cap;
    int32_t (*r)[4];                    /* left, top, right, bottom (right and bottom outside) */
};

enum { RS_AND = 1, RS_OR, RS_XOR, RS_DIFF, RS_COPY };

struct rset *rs_new(void);
void rs_free(struct rset *s);
int rs_add(struct rset *s, int32_t l, int32_t t, int32_t r, int32_t b);    /* (unnormalised: rs_norm after) */
struct rset *rs_rect(const int32_t r[4]);       /* (empty or inverted: an empty set) */
struct rset *rs_copy(const struct rset *s);
struct rset *rs_combine(const struct rset *a, const struct rset *b, int mode);   /* (0: out of memory) */
struct rset *rs_norm(const struct rset *s);     /* (overlaps merged: disjoint bands) */
int rs_kind(const struct rset *s);              /* 1 NULLREGION, 2 SIMPLEREGION, 3 COMPLEXREGION */
void rs_box(const struct rset *s, int32_t b[4]);
void rs_offset(struct rset *s, int32_t dx, int32_t dy);
int rs_has(const struct rset *s, int32_t x, int32_t y);
int rs_touches(const struct rset *s, const int32_t r[4]);
int rs_equal(const struct rset *a, const struct rset *b);
struct rset *rs_ellipse(int32_t l, int32_t t, int32_t r, int32_t b);
struct rset *rs_round_rect(int32_t l, int32_t t, int32_t r, int32_t b, int32_t ew, int32_t eh);
struct rset *rs_polygons(const int32_t *pts, const uint32_t *counts, uint32_t npolys, int winding);

#endif

/* notdwft: what Wine's configure would have said for freetype.c (FreeType there; linked in, see dlfcn.h) */
#define SONAME_LIBFREETYPE "freetype"
#define HAVE_FT2BUILD_H 1
typedef long (*notdwft_entry_t)(void *);   /* (wine/unixlib.h has unixlib_entry_t for Unix code only) */
#define unixlib_entry_t notdwft_entry_t

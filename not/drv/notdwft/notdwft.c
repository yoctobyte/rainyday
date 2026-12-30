/* notdwft.dll: the Unix side of Wine 11's dwrite.dll, which NOT has not got (no Unix side: Wine's DLLs run as
   plain PE code, 0145). Without it DirectWrite finds fonts but draws no glyph: their outlines, bitmaps and
   metrics come from FreeType there, and Qt 6's default font engine showed empty boxes (0236).
   Wine's dlls/dwrite/freetype.c is compiled unchanged into this DLL with ReactOS's FreeType (tools/notdwft-build.sh);
   notext.dll's Unix call dispatcher hands dwrite's calls to notdwft_call. */
#include <ft2build.h>
#include FT_GLYPH_H
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H
#include FT_SIZES_H
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define SYM(f) { #f, (void *)f }
static const struct { const char *name; void *p; } syms[] = {
    SYM(FT_Activate_Size), SYM(FT_Done_Face), SYM(FT_Done_FreeType), SYM(FT_Done_Glyph), SYM(FT_Done_Size),
    SYM(FT_Get_First_Char), SYM(FT_Get_Glyph), SYM(FT_Get_Kerning), SYM(FT_Get_Sfnt_Table), SYM(FT_Glyph_Copy),
    SYM(FT_Glyph_Get_CBox), SYM(FT_Glyph_Transform), SYM(FT_Init_FreeType), SYM(FT_Library_Version),
    SYM(FT_Load_Glyph), SYM(FT_Matrix_Multiply), SYM(FT_MulDiv), SYM(FT_New_Memory_Face), SYM(FT_New_Size),
    SYM(FT_Outline_Copy), SYM(FT_Outline_Decompose), SYM(FT_Outline_Done), SYM(FT_Outline_EmboldenXY),
    SYM(FT_Outline_Get_Bitmap), SYM(FT_Outline_New), SYM(FT_Outline_Transform), SYM(FT_Outline_Translate),
    SYM(FT_Set_Pixel_Sizes),
};

void *notdwft_sym(const char *name)
{
    for (unsigned i = 0; i < sizeof syms / sizeof *syms; i++)
        if (!strcmp(syms[i].name, name))
            return syms[i].p;
    return 0;
}

/* Wine's debug output: none (its header call says "off") */
int __cdecl __wine_dbg_output(const char *s) { (void)s; return 0; }
int __cdecl __wine_dbg_header(int cls, void *channel, const char *function)
{
    (void)cls; (void)channel; (void)function;
    return -1;
}
/* (Wine's headers are the UCRT's: its sprintf's one entry, for debugstr's; ReactOS's msvcrt has vsnprintf) */
static int __cdecl stdio_vsprintf(unsigned __int64 opt, char *buf, size_t n, const char *fmt, void *loc, va_list a)
{
    (void)opt; (void)loc;
    return _vsnprintf(buf, n, fmt, a);
}
#ifdef _WIN64
void *notdwft_imp_vsprintf __asm__("__imp___stdio_common_vsprintf") = (void *)stdio_vsprintf;
#else
void *notdwft_imp_vsprintf __asm__("__imp____stdio_common_vsprintf") = (void *)stdio_vsprintf;   /* (i386's C names: an underscore first) */
#endif

typedef long (*entry_t)(void *);
extern const entry_t __wine_unix_call_funcs[];
#define NOTDWFT_CALLS 10   /* (unixlib.h's unix_funcs_count) */
#define NOTDWFT_NOT_SUPPORTED ((long)0xc00000bb)

static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static long attached = NOTDWFT_NOT_SUPPORTED;
static BOOL CALLBACK attach(INIT_ONCE *o, void *p, void **c)
{
    (void)o; (void)p; (void)c;
    attached = __wine_unix_call_funcs[0](0);   /* (process_attach: FreeType's library) */
    return TRUE;
}

/* one of dwrite's Unix calls: CODE its unixlib.h number. FreeType started at the first (dwrite's own
   process_attach call never comes: its Unix side was not found when it loaded) */
__declspec(dllexport) long notdwft_call(unsigned code, void *args)
{
    InitOnceExecuteOnce(&once, attach, 0, 0);
    if (code <= 1)
        return attached;   /* (process_attach, process_detach: FreeType stays till the process ends) */
    if (attached || code >= NOTDWFT_CALLS)
        return NOTDWFT_NOT_SUPPORTED;
    return __wine_unix_call_funcs[code](args);
}

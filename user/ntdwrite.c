/* ntdwrite: DirectWrite the way Qt 6's default font engine uses it (0236): the system font collection, a family
   by name, its font face's glyph for 'A', its metrics, and the glyph's coverage from IDWriteGlyphRunAnalysis.
   Prints "ntdwrite: families N, arial F, glyph G, advance A, ink I: right" (else the step that failed, wrong) */
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <dwrite.h>
#include <stdio.h>

static int fail(const char *what, HRESULT hr)
{
    printf("ntdwrite: %s failed (%08lx): wrong\n", what, (unsigned long)hr);
    return 1;
}

int main(void)
{
    IDWriteFactory *f;
    IDWriteFontCollection *coll;
    IDWriteFontFamily *fam;
    IDWriteFont *font;
    IDWriteFontFace *face;
    IDWriteGlyphRunAnalysis *ga;
    UINT32 idx = 0, cp = 'A';
    UINT16 glyph = 0;
    BOOL exists = 0;
    DWRITE_GLYPH_METRICS gm;
    DWRITE_GLYPH_RUN run;
    RECT r;
    FLOAT adv = 0;
    DWRITE_GLYPH_OFFSET off = { 0, 0 };
    static BYTE tex[256 * 256];
    long ink = 0;
    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &IID_IDWriteFactory, (IUnknown **)&f);
    if (FAILED(hr)) return fail("DWriteCreateFactory", hr);
    if (FAILED(hr = IDWriteFactory_GetSystemFontCollection(f, &coll, FALSE))) return fail("GetSystemFontCollection", hr);
    UINT32 n = IDWriteFontCollection_GetFontFamilyCount(coll);
    if (FAILED(hr = IDWriteFontCollection_FindFamilyName(coll, L"Arial", &idx, &exists))) return fail("FindFamilyName", hr);
    printf("ntdwrite: %u families, Arial %s (%u)\n", n, exists ? "found" : "missing", idx);
    if (!exists) idx = 0;
    if (!n) return fail("no families", 0);
    if (FAILED(hr = IDWriteFontCollection_GetFontFamily(coll, idx, &fam))) return fail("GetFontFamily", hr);
    if (FAILED(hr = IDWriteFontFamily_GetFirstMatchingFont(fam, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                            DWRITE_FONT_STYLE_NORMAL, &font))) return fail("GetFirstMatchingFont", hr);
    if (FAILED(hr = IDWriteFont_CreateFontFace(font, &face))) return fail("CreateFontFace", hr);
    if (FAILED(hr = IDWriteFontFace_GetGlyphIndices(face, &cp, 1, &glyph))) return fail("GetGlyphIndices", hr);
    if (FAILED(hr = IDWriteFontFace_GetDesignGlyphMetrics(face, &glyph, 1, &gm, FALSE))) return fail("GetDesignGlyphMetrics", hr);
    DWRITE_FONT_METRICS fm;
    IDWriteFontFace_GetMetrics(face, &fm);
    adv = fm.designUnitsPerEm ? gm.advanceWidth * 32.0f / fm.designUnitsPerEm : 0;
    memset(&run, 0, sizeof run);
    run.fontFace = face; run.fontEmSize = 32; run.glyphCount = 1; run.glyphIndices = &glyph; run.glyphAdvances = &adv;
    run.glyphOffsets = &off;
    for (int mode = 0; mode < 2; mode++) {
        DWRITE_RENDERING_MODE rm = mode ? DWRITE_RENDERING_MODE_NATURAL : DWRITE_RENDERING_MODE_ALIASED;
        DWRITE_TEXTURE_TYPE tt = mode ? DWRITE_TEXTURE_CLEARTYPE_3x1 : DWRITE_TEXTURE_ALIASED_1x1;
        if (FAILED(hr = IDWriteFactory_CreateGlyphRunAnalysis(f, &run, 1.0f, NULL, rm, DWRITE_MEASURING_MODE_NATURAL, 0, 0, &ga)))
            return fail("CreateGlyphRunAnalysis", hr);
        if (FAILED(hr = IDWriteGlyphRunAnalysis_GetAlphaTextureBounds(ga, tt, &r))) return fail("GetAlphaTextureBounds", hr);
        long w = r.right - r.left, h = r.bottom - r.top, size = w * h * (mode ? 3 : 1), here = 0;
        printf("ntdwrite: %s bounds %ld,%ld %ldx%ld\n", mode ? "natural" : "aliased", r.left, r.top, w, h);
        if (size > 0 && size <= (long)sizeof tex) {
            if (FAILED(hr = IDWriteGlyphRunAnalysis_CreateAlphaTexture(ga, tt, &r, tex, size))) return fail("CreateAlphaTexture", hr);
            for (long i = 0; i < size; i++) here += tex[i] != 0;
        }
        if (!mode) ink = here; else ink = ink < here ? ink : here;
        IDWriteGlyphRunAnalysis_Release(ga);
    }
    int ok = glyph && gm.advanceWidth && ink > 20;
    printf("ntdwrite: families %s, arial %s, glyph %s, advance %s, ink %s: %s\n", n ? "some" : "none", exists ? "found" : "missing",
           glyph ? "some" : "0", gm.advanceWidth ? "some" : "0", ink > 20 ? "some" : "none", ok ? "right" : "wrong");
    printf("ntdwrite: (glyph %u, advance %u of %u, ink %ld)\n", glyph, gm.advanceWidth, fm.designUnitsPerEm, ink);
    return !ok;
}

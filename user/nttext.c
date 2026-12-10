/* NOT's win32k (ticket 0084, M4): text. A white window whose WM_PAINT
   writes in red with the GUI font (TextOut: gdi32's batched text), white
   on a blue rectangle (ExtTextOut, ETO_OPAQUE), and centred with a font
   of its own (CreateFont, DrawText: extents, then text). Then the metrics
   (GetTextMetrics, GetTextExtentPoint32, GetTextFace, GetCharWidth32,
   dialog base units) and the pixels read back (GetPixel): red only inside
   the first text's box, the opaque rectangle blue where no glyph is.
   "nttext.exe N": the window kept N seconds (a screenshot).
     x86_64-w64-mingw32-gcc -O2 -o nttext.exe nttext.c -luser32 -lgdi32 -lkernel32 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static int paints;
static SIZE ext;

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        HGDIOBJ old = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, RGB(255, 0, 0));
        SetBkMode(dc, TRANSPARENT);
        TextOutW(dc, 10, 10, L"Hello, NOT", 10);
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkColor(dc, RGB(0, 0, 255));
        RECT o = { 10, 40, 150, 60 };
        ExtTextOutW(dc, 14, 43, ETO_OPAQUE, &o, L"Opaque", 6, 0);
        HFONT big = CreateFontW(-24, 0, 0, 0, FW_BOLD, 0, 0, 0, 0, 0, 0, 0, 0, L"Arial");
        SelectObject(dc, big);
        SetTextColor(dc, RGB(0, 0, 0));
        RECT r = { 0, 70, 300, 110 };
        DrawTextW(dc, L"Big text", -1, &r, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        SelectObject(dc, old);
        DeleteObject(big);
        EndPaint(h, &ps);
        paints++;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static int fam_all, fam_tahoma, fam_courier, fam_bad;

static int CALLBACK fam_cb(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM l)
{
    const ENUMLOGFONTEXW *e = (const ENUMLOGFONTEXW *)lf;
    if (type != TRUETYPE_FONTTYPE || tm->tmHeight <= 0 || lstrcmpW(e->elfFullName, lf->lfFaceName))
        fam_bad++;
    if (l == 0) {
        fam_all++;
        fam_tahoma += !lstrcmpW(lf->lfFaceName, L"Tahoma");
    } else
        fam_courier += !lstrcmpW(lf->lfFaceName, L"Courier New") && (lf->lfPitchAndFamily & 3) == FIXED_PITCH;
    return 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"NotText";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc))
        return 1;
    HWND h = CreateWindowExW(0, L"NotText", L"Text in NOT", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 320, 160, 0, 0,
                             wc.hInstance, 0);
    if (!h)
        return 1;
    UpdateWindow(h);
    printf("nttext: %d paint%s\n", paints, paints == 1 ? "" : "s");

    HDC dc = GetDC(h);
    SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    TEXTMETRICW tm;
    WCHAR face[64] = { 0 };
    int widths[3] = { 0 };
    if (GetTextMetricsW(dc, &tm))
        printf("nttext: GUI font: height %ld ascent %ld descent %ld average %ld weight %ld\n", tm.tmHeight, tm.tmAscent,
               tm.tmDescent, tm.tmAveCharWidth, tm.tmWeight);
    if (GetTextExtentPoint32W(dc, L"Hello, NOT", 10, &ext))
        printf("nttext: extent of the greeting %ldx%ld\n", ext.cx, ext.cy);
    int n = GetTextFaceW(dc, 64, face);
    printf("nttext: face %ls (%d)\n", face, n);
    if (GetCharWidth32W(dc, 'i', 'k', widths))
        printf("nttext: widths of i j k: %d %d %d\n", widths[0], widths[1], widths[2]);
    LONG du = GetDialogBaseUnits();
    printf("nttext: dialog base units %d %d\n", LOWORD(du), HIWORD(du));

    /* the pixels: red only in the greeting's box (10,10 and its extent); blue in the opaque rectangle's corner */
    int in = 0, out = 0;
    for (int y = 6; y < 10 + ext.cy + 4; y++)
        for (int x = 6; x < 10 + ext.cx + 4; x++) {
            COLORREF p = GetPixel(dc, x, y);
            int red = GetRValue(p) > 200 && GetGValue(p) < 120 && GetBValue(p) < 120;
            int inside = x >= 10 && x < 10 + ext.cx && y >= 10 && y < 10 + ext.cy;
            if (red)
                inside ? in++ : out++;
        }
    printf("nttext: red pixels: %s inside the box, %d outside\n", in > 30 ? "many" : "too few", out);
    COLORREF corner = GetPixel(dc, 11, 41), mid = GetPixel(dc, 140, 58);
    printf("nttext: opaque rectangle %06lx %06lx\n", corner, mid);
    int dark = 0;
    for (int x = 0; x < 300; x++)
        for (int y = 72; y < 108; y += 2)
            if (GetPixel(dc, x, y) == RGB(0, 0, 0))
                dark++;
    printf("nttext: big text: %s\n", dark > 40 ? "drawn" : "missing");
    /* DrawState's disabled text (a monochrome bitmap's text, then blitted twice: highlight, shadow) */
    HDC md = CreateCompatibleDC(dc);
    HBITMAP mb = CreateCompatibleBitmap(dc, 120, 30), ob = (HBITMAP)SelectObject(md, mb);
    RECT mr = { 0, 0, 120, 30 };
    FillRect(md, &mr, GetSysColorBrush(COLOR_BTNFACE));
    SelectObject(md, GetStockObject(DEFAULT_GUI_FONT));
    BOOL ds = DrawStateW(md, 0, 0, (LPARAM)L"HHHH", 4, 4, 4, 0, 0, DST_TEXT | DSS_DISABLED);
    int shadow = 0, light = 0, other = 0;
    for (int y = 0; y < 30; y++)
        for (int x = 0; x < 120; x++) {
            COLORREF p = GetPixel(md, x, y);
            if (p == GetSysColor(COLOR_3DSHADOW))
                shadow++;
            else if (p == GetSysColor(COLOR_3DHILIGHT))
                light++;
            else if (p != GetSysColor(COLOR_BTNFACE))
                other++;
        }
    SelectObject(md, ob);
    DeleteObject(mb);
    DeleteDC(md);
    printf("nttext: disabled %d shadow %d light %d other %d\n", ds, shadow, light, other);
    if (ds && shadow > 40 && light > 20 && !other)
        printf("nttext: disabled text right\n");
    LOGFONTW q = { .lfCharSet = DEFAULT_CHARSET };
    EnumFontFamiliesExW(dc, &q, fam_cb, 0, 0);
    lstrcpyW(q.lfFaceName, L"Courier New");
    EnumFontFamiliesExW(dc, &q, fam_cb, 1, 0);
    lstrcpyW(q.lfFaceName, L"No Such Face");
    int none = EnumFontFamiliesExW(dc, &q, fam_cb, 2, 0);
    printf("nttext: families %d tahoma %d courier %d bad %d none %d\n", fam_all, fam_tahoma, fam_courier, fam_bad, none);
    if (fam_all >= 4 && fam_tahoma == 1 && fam_courier == 1 && !fam_bad)
        printf("nttext: font families right\n");
    {   /* a face whose file is not there (Verdana: the test's fonts lack it): drawn by a like one, Arial */
        TEXTMETRICW vt[2] = { 0 };
        SIZE vs[2] = { 0 };
        static const WCHAR *const vface[2] = { L"Verdana", L"Arial" };
        for (int i = 0; i < 2; i++) {
            HFONT vf = CreateFontW(-16, 0, 0, 0, 400, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, vface[i]);
            HGDIOBJ of = SelectObject(dc, vf);
            GetTextMetricsW(dc, &vt[i]);
            GetTextExtentPoint32W(dc, L"Hello, NOT", 10, &vs[i]);
            SelectObject(dc, of);
            DeleteObject(vf);
        }
        printf("nttext: Verdana %ld/%ld wide (Arial %ld/%ld), family %02x\n", vt[0].tmAveCharWidth, vs[0].cx,
               vt[1].tmAveCharWidth, vs[1].cx, vt[0].tmPitchAndFamily & 0xF0);
        if (vt[0].tmAveCharWidth == vt[1].tmAveCharWidth && vs[0].cx == vs[1].cx && vt[0].tmHeight == vt[1].tmHeight)
            printf("nttext: Verdana drawn by Arial\n");
    }
    ReleaseDC(h, dc);
    if (argc > 1) {
        printf("nttext: holding the window %d s\n", atoi(argv[1]));
        Sleep(1000 * (DWORD)atoi(argv[1]));
    }
    DestroyWindow(h);
    printf("nttext: done\n");
    return 0;
}

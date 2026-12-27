/* NOT's win32k (ticket 0084, M4): painting. A visible window, its class
   background white (COLOR_WINDOW): UpdateWindow sends WM_PAINT, whose
   BeginPaint erases (WM_ERASEBKGND: DefWindowProc fills the class brush)
   and whose handler fills a red rectangle with a brush of its own
   (FillRect: gdi32's batched PatBlt). Then the pixels read back through
   gdi32 (GetPixel on a GetDC): white, red, white at the edges. Nothing
   needs a display: the window's pixels are NOT's. "ntpaint.exe N": the
   window kept N seconds before it goes (tools/notxtest.sh: a screenshot).
     x86_64-w64-mingw32-gcc -O2 -o ntpaint.exe ntpaint.c -luser32 -lgdi32 -lkernel32 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static int paints, erases, ps_hdc_bad;   /* (ps_hdc_bad: PAINTSTRUCT.hdc not BeginPaint's answer) */

static int xt_back;
static int hk_create, hk_create_old, hk_destroy, hk_cwp, hk_msgfilter;
static LRESULT hk_ret;
static HHOOK hk_cbt_old;

static LRESULT CALLBACK cbt_old(int code, WPARAM w, LPARAM l)     /* (the older: reached by CallNextHookEx) */
{
    if (code == HCBT_CREATEWND)
        hk_create_old++;
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK cbt_new(int code, WPARAM w, LPARAM l)
{
    if (code == HCBT_CREATEWND) {
        CBT_CREATEWNDW *cw = (CBT_CREATEWNDW *)l;
        hk_create++;
        if (cw->lpcs->lpszName && !lstrcmpW(cw->lpcs->lpszName, L"veto"))
            return 1;
        if (cw->lpcs->lpszName && !lstrcmpW(cw->lpcs->lpszName, L"moved"))
            cw->lpcs->x = 33, cw->lpcs->cy = 21;
    }
    if (code == HCBT_DESTROYWND)
        hk_destroy++;
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK cwp_hook(int code, WPARAM w, LPARAM l)
{
    CWPSTRUCT *p = (CWPSTRUCT *)l;
    if (p->message == WM_USER + 3 && p->wParam == 7)
        hk_cwp++;
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK cwpr_hook(int code, WPARAM w, LPARAM l)
{
    CWPRETSTRUCT *p = (CWPRETSTRUCT *)l;
    if (p->message == WM_USER + 3 && p->wParam == 7)
        hk_ret = p->lResult;
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK getmsg_hook(int code, WPARAM w, LPARAM l)
{
    MSG *m = (MSG *)l;
    if (m->message == WM_USER + 6)
        m->wParam = 6;                  /* (changed on its way) */
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK msgfilter_hook(int code, WPARAM w, LPARAM l)
{
    MSG *m = (MSG *)l;
    if (code == 42 && m->message == WM_USER + 7) {
        hk_msgfilter++;
        return 1;
    }
    return CallNextHookEx(0, code, w, l);
}
static LRESULT xt_cb_res[2];
static ULONG_PTR xt_cb_ctx[2];

static void CALLBACK xt_cb(HWND h, UINT m, ULONG_PTR ctx, LRESULT r)
{
    (void)h, (void)m;
    int i = ctx == 77 ? 0 : 1;
    xt_cb_ctx[i] = ctx;
    xt_cb_res[i] = r;
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_ERASEBKGND)
        erases++;
    if (m == WM_USER + 3) {
        xt_back++;
        return (LRESULT)(w + 100);
    }
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (ps.hdc != dc || !dc)
            ps_hdc_bad++;
        HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
        RECT r = { 10, 10, 50, 30 };
        FillRect(dc, &r, red);
        EndPaint(h, &ps);
        DeleteObject(red);
        paints++;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* cross-thread SendMessage: a worker thread's window; the main thread sends to it, and it sends back to the
   main thread's window while the main thread still waits in its send (run there, nested) */
static HWND xt_main, xt_win;
static HANDLE xt_ready;

static LRESULT CALLBACK xt_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_USER + 1)
        return (LRESULT)(w * 3);
    if (m == WM_USER + 2)            /* (back to the main thread, while it waits in its send) */
        return SendMessageW(xt_main, WM_USER + 3, w, 0) + 1;
    if (m == WM_USER + 5) {             /* (slow: SendMessageTimeout gives up) */
        Sleep(1500);
        return 9;
    }
    if (m == WM_USER + 4) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI xt_thread(void *p)
{
    (void)p;
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = xt_proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"NotXT";
    RegisterClassW(&wc);
    xt_win = CreateWindowExW(0, L"NotXT", L"xt", 0, 0, 0, 10, 10, HWND_MESSAGE, 0, wc.hInstance, 0);
    SetEvent(xt_ready);
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0)
        DispatchMessageW(&msg);
    return 0;
}

static HWND cr_no;
static int cr_act, cr_focus, cr_minmax;

static LRESULT CALLBACK cbt_refuse(int code, WPARAM w, LPARAM l)
{
    if (code == HCBT_ACTIVATE)
        cr_act++;
    if (code == HCBT_SETFOCUS)
        cr_focus++;
    if (code == HCBT_MINMAX)
        cr_minmax++;
    if ((code == HCBT_ACTIVATE || code == HCBT_SETFOCUS || code == HCBT_MINMAX) && cr_no && (HWND)w == cr_no)
        return 1;
    return CallNextHookEx(0, code, w, l);
}

BOOL WINAPI SetShellWindow(HWND);     /* (user32's, undocumented: not in the headers) */

static int mon_n;
static RECT mon_r;
static BOOL CALLBACK mon_cb(HMONITOR m, HDC d, LPRECT r, LPARAM l)
{
    mon_n++;
    mon_r = *r;
    return TRUE;
}

/* WM_PAINT filling its whole client area: BeginPaint's DC is clipped to the update area */
static HBRUSH up_brush;
static LRESULT CALLBACK upproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        RECT r;
        HDC d = BeginPaint(h, &ps);
        GetClientRect(h, &r);
        FillRect(d, &r, up_brush);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* a parent without WS_CLIPCHILDREN that updates its child in its WM_PAINT before painting itself white over
   it all (as comctl32's list view its header); the child red */
static LRESULT CALLBACK tr_none(HWND h, UINT m, WPARAM w, LPARAM l)    /* (paints nothing, erases nothing) */
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND)
        return 1;
    return DefWindowProcW(h, m, w, l);
}
static LRESULT CALLBACK tr_parent(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        RECT r;
        HDC d = BeginPaint(h, &ps);
        GetClientRect(h, &r);
        HBRUSH red = CreateSolidBrush(RGB(200, 0, 0));
        FillRect(d, &r, red);
        DeleteObject(red);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static HWND oc_child;
static LRESULT CALLBACK oc_parent(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        UpdateWindow(oc_child);
        PAINTSTRUCT ps;
        RECT r;
        HDC d = BeginPaint(h, &ps);
        GetClientRect(h, &r);
        FillRect(d, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static LRESULT CALLBACK oc_kid(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        RECT r;
        HDC d = BeginPaint(h, &ps);
        GetClientRect(h, &r);
        HBRUSH red = CreateSolidBrush(RGB(200, 0, 0));
        FillRect(d, &r, red);
        DeleteObject(red);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* "clip": the clipboard's text shown (\r \n as such, UTF-8), then its own put there (the host's clipboard, with a
   display helper: tools/notxtest.sh) */
static int clip_mode(void)
{
    char got[256] = "", show[512];
    if (!OpenClipboard(0))
        return 1;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const WCHAR *w = h ? GlobalLock(h) : 0;
    if (w) {
        WideCharToMultiByte(CP_UTF8, 0, w, -1, got, sizeof got, 0, 0);
        GlobalUnlock(h);
    }
    size_t k = 0;
    for (const char *p = got; *p && k + 3 < sizeof show; p++) {
        if (*p == '\r' || *p == '\n')
            show[k++] = '\\', show[k++] = *p == '\r' ? 'r' : 'n';
        else
            show[k++] = *p;
    }
    show[k] = 0;
    printf("ntpaint: clip got [%s]\n", show);
    static const WCHAR mine[] = L"from windows\r\nzwei \x00fc";
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof mine);
    memcpy(GlobalLock(g), mine, sizeof mine);
    GlobalUnlock(g);
    EmptyClipboard();
    BOOL set = SetClipboardData(CF_UNICODETEXT, g) != 0;
    CloseClipboard();
    printf("ntpaint: clip set %d\n", set);
    return 0;
}

/* "clipimg": the host's image read as CF_DIB (its corners) and CF_BITMAP (its size); then a 3x2 bitmap of its
   own put there (its top left 1,2,3; the rest white) */
static int clipimg_mode(void)
{
    if (!OpenClipboard(0))
        return 1;
    HANDLE h = GetClipboardData(CF_DIB);
    BITMAPINFOHEADER *bi = h ? GlobalLock(h) : 0;
    if (bi && bi->biBitCount == 32 && bi->biCompression == BI_RGB && bi->biHeight > 0) {
        DWORD *px = (DWORD *)((BYTE *)bi + bi->biSize);
        long w = bi->biWidth, ht = bi->biHeight;
        printf("ntpaint: clipimg dib %ldx%ld top left %06lx bottom right %06lx\n", w, ht,
               (unsigned long)(px[(ht - 1) * w] & 0xFFFFFF), (unsigned long)(px[w - 1] & 0xFFFFFF));
    } else
        printf("ntpaint: clipimg dib none\n");
    if (bi)
        GlobalUnlock(h);
    BITMAP bo = { 0 };
    HBITMAP hb = GetClipboardData(CF_BITMAP);
    if (hb)
        GetObjectW(hb, sizeof bo, &bo);
    printf("ntpaint: clipimg bitmap %ldx%ld\n", bo.bmWidth, bo.bmHeight);
    HDC sdc = GetDC(0), m = CreateCompatibleDC(sdc);
    HBITMAP b = CreateCompatibleBitmap(sdc, 3, 2);
    HGDIOBJ old = SelectObject(m, b);
    RECT r = { 0, 0, 3, 2 };
    FillRect(m, &r, GetStockObject(WHITE_BRUSH));
    SetPixel(m, 0, 0, RGB(1, 2, 3));
    SelectObject(m, old);
    DeleteDC(m);
    ReleaseDC(0, sdc);
    EmptyClipboard();
    BOOL set = SetClipboardData(CF_BITMAP, b) != 0;
    CloseClipboard();
    printf("ntpaint: clipimg set %d\n", set);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "clip"))
        return clip_mode();
    if (argc > 1 && !strcmp(argv[1], "clipimg"))
        return clipimg_mode();
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"NotPaint";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc))
        return 1;
    HWND h = CreateWindowExW(0, L"NotPaint", L"paint", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 150, 0, 0,
                             wc.hInstance, 0);
    if (!h)
        return 1;
    printf("ntpaint: window %s\n", IsWindowVisible(h) ? "visible" : "hidden");
    UpdateWindow(h);
    if (paints == 1 && erases == 1)
        printf("ntpaint: WM_PAINT and WM_ERASEBKGND once each\n");
    else
        printf("ntpaint: %d paints, %d erases\n", paints, erases);
    printf("ntpaint: PAINTSTRUCT's hdc %s\n", ps_hdc_bad ? "wrong" : "BeginPaint's");
    UpdateWindow(h);
    if (paints == 1)
        printf("ntpaint: painted, so no second WM_PAINT\n");
    HDC dc = GetDC(h);
    COLORREF a = GetPixel(dc, 5, 5), b = GetPixel(dc, 20, 20), c = GetPixel(dc, 49, 29), d = GetPixel(dc, 50, 30);
    printf("ntpaint: pixels %06lx %06lx %06lx %06lx\n", a, b, c, d);
    if (a == RGB(255, 255, 255) && b == RGB(255, 0, 0) && c == RGB(255, 0, 0) && d == RGB(255, 255, 255))
        printf("ntpaint: the background white, the rectangle red, its edges exact\n");
    ReleaseDC(h, dc);
    InvalidateRect(h, 0, TRUE);
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
    if (paints == 2)
        printf("ntpaint: invalidated: WM_PAINT again through the message loop\n");
    /* bitmaps: a memory DC filled blue, blitted (SRCCOPY, then SRCINVERT over itself: black); a 2x2 DIB
       stretched to 20x20; a monochrome bitmap's 0s in the destination's text colour */
    dc = GetDC(h);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bm = CreateCompatibleBitmap(dc, 20, 20);
    HGDIOBJ old = SelectObject(mem, bm);
    RECT r20 = { 0, 0, 20, 20 };
    FillRect(mem, &r20, CreateSolidBrush(RGB(0, 0, 255)));
    BitBlt(dc, 100, 60, 20, 20, mem, 0, 0, SRCCOPY);
    COLORREF blue = GetPixel(dc, 110, 70);
    BitBlt(dc, 100, 60, 20, 20, mem, 0, 0, SRCINVERT);
    COLORREF black = GetPixel(dc, 110, 70);
    BITMAP info = { 0 };
    GetObjectW(bm, sizeof info, &info);
    static const DWORD px[4] = { 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF };   /* (BGRX: red, green; blue, white) */
    BITMAPINFO bi = { { sizeof bi.bmiHeader, 2, -2, 1, 32, BI_RGB } };
    StretchDIBits(dc, 130, 60, 20, 20, 0, 0, 2, 2, px, &bi, DIB_RGB_COLORS, SRCCOPY);
    COLORREF q[4] = { GetPixel(dc, 135, 65), GetPixel(dc, 145, 65), GetPixel(dc, 135, 75), GetPixel(dc, 145, 75) };
    static const WORD zeros[8] = { 0 };
    HBITMAP mono = CreateBitmap(8, 8, 1, 1, zeros);
    SelectObject(mem, mono);
    SetTextColor(dc, RGB(0, 128, 0));
    BitBlt(dc, 100, 90, 8, 8, mem, 0, 0, SRCCOPY);
    COLORREF fg = GetPixel(dc, 104, 94);
    SelectObject(mem, old);
    DeleteObject(mono);
    DeleteObject(bm);
    DeleteDC(mem);
    ReleaseDC(h, dc);
    printf("ntpaint: blits %06lx %06lx; bitmap %ldx%ld %d bits; dib %06lx %06lx %06lx %06lx; mono %06lx\n", blue, black,
           info.bmWidth, info.bmHeight, info.bmBitsPixel, q[0], q[1], q[2], q[3], fg);
    if (blue == RGB(0, 0, 255) && black == 0 && info.bmWidth == 20 && info.bmBitsPixel == 32 && q[0] == RGB(255, 0, 0) &&
        q[1] == RGB(0, 255, 0) && q[2] == RGB(0, 0, 255) && q[3] == RGB(255, 255, 255) && fg == RGB(0, 128, 0))
        printf("ntpaint: memory DCs, BitBlt, StretchDIBits, monochrome bitmaps right\n");
    {   /* SetBitmapBits, GetBitmapBits: a 32-bit 3x2 bitmap's BGRX rows and a monochrome 8x2's WORD rows round */
        static const DWORD in32[6] = { 0x0000FF, 0x00FF00, 0xFF0000, 0x123456, 0xFFFFFF, 0 };
        static const BYTE in1[4] = { 0xA5, 0, 0x0F, 0 };
        DWORD out32[6] = { 0 };
        BYTE out1[4] = { 0 };
        HBITMAP b32 = CreateBitmap(3, 2, 1, 32, 0), b1 = CreateBitmap(8, 2, 1, 1, 0);
        LONG s32 = SetBitmapBits(b32, sizeof in32, in32), g32 = GetBitmapBits(b32, sizeof out32, out32);
        LONG s1 = SetBitmapBits(b1, sizeof in1, in1), g1 = GetBitmapBits(b1, sizeof out1, out1);
        printf("ntpaint: bitmap bits set %ld got %ld: %06lx %06lx; mono set %ld got %ld: %02x %02x\n", s32, g32,
               out32[0], out32[3], s1, g1, out1[0], out1[2]);
        if (s32 == 24 && g32 == 24 && !memcmp(in32, out32, sizeof in32) && s1 == 4 && g1 == 4 && out1[0] == 0xA5 &&
            out1[2] == 0x0F)
            printf("ntpaint: SetBitmapBits, GetBitmapBits right\n");
        DeleteObject(b32);
        DeleteObject(b1);
    }
    /* lines and shapes: a magenta pen, a green brush; the line's last point not drawn; DSTINVERT */
    dc = GetDC(h);
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 0, 255));
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, CreateSolidBrush(RGB(0, 255, 0)));
    MoveToEx(dc, 10, 100, 0);
    LineTo(dc, 60, 100);
    Rectangle(dc, 70, 100, 90, 120);
    Ellipse(dc, 150, 95, 180, 121);
    POINT tri[3] = { { 10, 105 }, { 40, 105 }, { 25, 120 } };
    Polygon(dc, tri, 3);
    PatBlt(dc, 100, 60, 1, 1, DSTINVERT);
    COLORREF l1 = GetPixel(dc, 30, 100), l2 = GetPixel(dc, 60, 100), r1 = GetPixel(dc, 70, 110), r2 = GetPixel(dc, 80, 110),
             r3 = GetPixel(dc, 90, 110), e = GetPixel(dc, 165, 108), pg = GetPixel(dc, 25, 109), inv = GetPixel(dc, 100, 60);
    DeleteObject(SelectObject(dc, ob));
    SelectObject(dc, op);
    DeleteObject(pen);
    ReleaseDC(h, dc);
    printf("ntpaint: shapes %06lx %06lx %06lx %06lx %06lx %06lx %06lx %06lx\n", l1, l2, r1, r2, r3, e, pg, inv);
    if (l1 == RGB(255, 0, 255) && l2 == RGB(255, 255, 255) && r1 == RGB(255, 0, 255) && r2 == RGB(0, 255, 0) &&
        r3 == RGB(255, 255, 255) && e == RGB(0, 255, 0) && pg == RGB(0, 255, 0) && inv == RGB(255, 255, 255))
        printf("ntpaint: lines, rectangles, ellipses, polygons, DSTINVERT right\n");
    {   /* in a memory DC (wxWidgets' calls): RoundRect's corners left out; GradientFill blue to red; MaskBlt's
           source only where the mask is 1 (MAKEROP4(SRCCOPY, DSTCOPY)); SetMapMode, SetArcDirection set and told */
        HDC m = CreateCompatibleDC(0), s = CreateCompatibleDC(0);
        HBITMAP mb = CreateBitmap(40, 20, 1, 32, 0), sb = CreateBitmap(4, 1, 1, 32, 0);
        static const BYTE mbits[2] = { 0xA0, 0 };
        HBITMAP mask = CreateBitmap(4, 1, 1, 1, mbits);
        HGDIOBJ om = SelectObject(m, mb), os = SelectObject(s, sb);
        PatBlt(m, 0, 0, 40, 20, WHITENESS);
        HBRUSH g = CreateSolidBrush(RGB(0, 255, 0));
        RECT sr = { 0, 0, 4, 1 };
        FillRect(s, &sr, g);
        DeleteObject(g);
        HGDIOBJ opn = SelectObject(m, GetStockObject(BLACK_PEN)), obr = SelectObject(m, CreateSolidBrush(RGB(255, 0, 0)));
        BOOL rr = RoundRect(m, 0, 0, 20, 20, 10, 10);
        COLORREF rc = GetPixel(m, 10, 10), rk = GetPixel(m, 0, 0), re = GetPixel(m, 10, 0);
        DeleteObject(SelectObject(m, obr));
        SelectObject(m, opn);
        TRIVERTEX tv[2] = { { 20, 0, 0, 0, 0xFF00, 0 }, { 40, 10, 0xFF00, 0, 0, 0 } };
        GRADIENT_RECT gr = { 0, 1 };
        BOOL (WINAPI *gfill)(HDC, TRIVERTEX *, ULONG, void *, ULONG, ULONG) =   /* (gdi32's, msimg32's GradientFill) */
            (BOOL (WINAPI *)(HDC, TRIVERTEX *, ULONG, void *, ULONG, ULONG))GetProcAddress(GetModuleHandleA("gdi32.dll"),
                                                                             "GdiGradientFill");
        BOOL gf = gfill && gfill(m, tv, 2, &gr, 1, GRADIENT_FILL_RECT_H);
        COLORREF g0 = GetPixel(m, 20, 5), g1 = GetPixel(m, 39, 5);
        BOOL mk = MaskBlt(m, 20, 15, 4, 1, s, 0, 0, mask, 0, 0, MAKEROP4(SRCCOPY, 0x00AA0029));
        COLORREF k0 = GetPixel(m, 20, 15), k1 = GetPixel(m, 21, 15), k2 = GetPixel(m, 22, 15);
        int mm = SetMapMode(m, MM_TEXT), ad = SetArcDirection(m, AD_CLOCKWISE), ad2 = GetArcDirection(m);
        SelectObject(m, om);
        SelectObject(s, os);
        DeleteObject(mb), DeleteObject(sb), DeleteObject(mask);
        DeleteDC(m), DeleteDC(s);
        printf("ntpaint: roundrect %d %06lx %06lx %06lx; gradient %d %06lx %06lx; maskblt %d %06lx %06lx %06lx; "
               "map mode %d, arc %d %d\n", rr, rc, rk, re, gf, g0, g1, mk, k0, k1, k2, mm, ad, ad2);
        if (rr && rc == RGB(255, 0, 0) && rk == RGB(255, 255, 255) && re == 0 && gf && GetBValue(g0) > 0xE0 &&
            GetRValue(g0) < 0x20 && GetRValue(g1) > 0xE0 && GetBValue(g1) < 0x20 && mk && k0 == RGB(0, 255, 0) &&
            k1 == RGB(255, 255, 255) && k2 == RGB(0, 255, 0) && mm == MM_TEXT && ad == AD_COUNTERCLOCKWISE &&
            ad2 == AD_CLOCKWISE)
            printf("ntpaint: RoundRect, GradientFill, MaskBlt, map mode and arc direction right\n");
    }
    {   /* GetQueueStatus (Qt's event loop asks on every pass): a posted message new and waiting, then waiting only;
           the font-smoothing parameters; GetConsoleWindow with no console: none */
        MSG qm;
        PeekMessageW(&qm, 0, 0, 0, PM_NOREMOVE);   /* (a queue for the thread) */
        while (PeekMessageW(&qm, 0, 0, 0, PM_REMOVE))
            ;
        PostThreadMessageW(GetCurrentThreadId(), WM_APP + 7, 0, 0);
        DWORD q1 = GetQueueStatus(QS_POSTMESSAGE), q2 = GetQueueStatus(QS_POSTMESSAGE);
        while (PeekMessageW(&qm, 0, 0, 0, PM_REMOVE))
            ;
        UINT st = 0, sc = 0;
        BOOL s1 = SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &st, 0);
        BOOL s2 = SystemParametersInfoW(SPI_GETFONTSMOOTHINGCONTRAST, 0, &sc, 0);
        HWND cw = GetConsoleWindow();
        printf("ntpaint: queue status %#lx %#lx; smoothing %d %u %d %u; console window %p\n", q1, q2, s1, st, s2, sc, (void *)cw);
        if (q1 == ((QS_POSTMESSAGE << 16) | QS_POSTMESSAGE) && q2 == (QS_POSTMESSAGE << 16) && s1 && st == 1 && s2 &&
            sc >= 1000 && sc <= 2200 && !cw)
            printf("ntpaint: queue status, font smoothing, console window right\n");
        /* a WM_QUIT posted (not PostQuitMessage's): GetMessage FALSE for it too (Far ends its window thread so) */
        PostThreadMessageW(GetCurrentThreadId(), WM_QUIT, 7, 0);
        BOOL g1 = GetMessageW(&qm, 0, 0, 0);
        UINT m1 = qm.message;
        WPARAM w1 = qm.wParam;
        PostThreadMessageW(GetCurrentThreadId(), WM_APP + 8, 0, 0);
        BOOL g2 = GetMessageW(&qm, 0, 0, 0);
        printf("ntpaint: posted quit: %d %#x %d, then %d %#x\n", g1, m1, (int)w1, g2, qm.message);
        if (!g1 && m1 == WM_QUIT && w1 == 7 && g2 == 1 && qm.message == WM_APP + 8)
            printf("ntpaint: a posted WM_QUIT ends GetMessage right\n");
    }
    {   /* text into a DIB section, its bits read straight after, no GDI call between (Qt 5's glyphs: 0200): gdi32
           batches no text for such a DC (DC_DIBSECTION) */
        BITMAPINFO bt = { { sizeof(BITMAPINFOHEADER), 64, -32, 1, 32, BI_RGB } };
        DWORD *tb = 0;
        HBITMAP tds = CreateDIBSection(0, &bt, DIB_RGB_COLORS, (void **)&tb, 0, 0);
        HDC tdc = CreateCompatibleDC(0);
        HGDIOBJ tob = SelectObject(tdc, tds);
        HGDIOBJ tof = SelectObject(tdc, GetStockObject(DEFAULT_GUI_FONT));
        memset(tb, 0, 64 * 32 * 4);
        SetTextColor(tdc, RGB(255, 255, 255));
        SetBkMode(tdc, TRANSPARENT);
        ExtTextOutW(tdc, 2, 2, 0, 0, L"Media", 5, 0);
        int lit = 0;
        for (int k = 0; tb && k < 64 * 32; k++)
            lit += (tb[k] & 0xFFFFFF) != 0;
        SelectObject(tdc, tof);
        SelectObject(tdc, tob);
        DeleteDC(tdc);
        DeleteObject(tds);
        printf("ntpaint: dib text %d lit\n", lit);
        if (lit > 10)
            printf("ntpaint: text into a DIB section there at once\n");
    }
    /* DIB sections: 24-bit bottom-up and 8-bit with a palette; the program's writes seen by GDI, GDI's in the bits */
    BITMAPINFO bi24 = { { sizeof(BITMAPINFOHEADER), 4, 4, 1, 24, BI_RGB } };
    BYTE *bits = 0;
    HBITMAP ds = CreateDIBSection(0, &bi24, DIB_RGB_COLORS, (void **)&bits, 0, 0);
    HDC md = CreateCompatibleDC(0);
    COLORREF d0 = 1, d1 = 1;
    int got = 0, b1 = -1, b2 = -1, b3 = -1;
    DIBSECTION dsi;
    if (ds && bits) {
        bits[0] = 0, bits[1] = 0, bits[2] = 255;        /* (row 0 of the bits: the bottom one; pixel 0: red) */
        HGDIOBJ old = SelectObject(md, ds);
        d0 = GetPixel(md, 0, 3);
        PatBlt(md, 1, 0, 1, 1, BLACKNESS);              /* (top row, x 1: the last row of the bits) */
        SetPixel(md, 2, 0, RGB(0, 0, 255));
        GdiFlush();
        b1 = bits[3 * 12 + 3], b2 = bits[3 * 12 + 6], b3 = bits[3 * 12 + 8];   /* (12: stride 12, row 3) */
        d1 = GetPixel(md, 0, 0);
        SelectObject(md, old);
        got = GetObject(ds, sizeof dsi, &dsi);
    }
    printf("ntpaint: dib section %06lx %06lx; bits %d %d %d; object %d %ld %d %s\n", d0, d1, b1, b2, b3, got,
           got ? dsi.dsBm.bmWidthBytes : 0, got ? dsi.dsBm.bmBitsPixel : 0, got && dsi.dsBm.bmBits == bits ? "same" : "other");
    if (d0 == RGB(255, 0, 0) && b1 == 0 && b2 == 255 && b3 == 0 && got == sizeof dsi && dsi.dsBm.bmWidthBytes == 12 &&
        dsi.dsBm.bmBitsPixel == 24 && dsi.dsBm.bmBits == bits)
        printf("ntpaint: DIB sections shared both ways\n");
    /* GetDIBits: a 2x2 bitmap's red (0,0) and green (1,1) as 24-bit bottom-up rows; its format asked first */
    HDC sdc = GetDC(0);
    HBITMAP cb = CreateCompatibleBitmap(sdc, 2, 2);
    ReleaseDC(0, sdc);
    HGDIOBJ oc = SelectObject(md, cb);
    SetPixel(md, 0, 0, RGB(255, 0, 0));
    SetPixel(md, 1, 1, RGB(0, 255, 0));
    SelectObject(md, oc);
    BITMAPINFO gq = { { sizeof(BITMAPINFOHEADER) } };
    int f0 = GetDIBits(md, cb, 0, 2, 0, &gq, DIB_RGB_COLORS), qbpp = gq.bmiHeader.biBitCount;
    BYTE gpx[16] = { 0 };
    gq.bmiHeader.biBitCount = 24;
    gq.bmiHeader.biCompression = BI_RGB;
    int f1 = GetDIBits(md, cb, 0, 2, gpx, &gq, DIB_RGB_COLORS);
    printf("ntpaint: getdibits %d %d bits %d; rows %d %d %d / %d %d %d\n", f0, f1, qbpp, gpx[3], gpx[4], gpx[5], gpx[8], gpx[9], gpx[10]);
    if (f0 && qbpp == 32 && f1 == 2 && gpx[3] == 0 && gpx[4] == 255 && gpx[5] == 0 && gpx[8] == 0 && gpx[9] == 0 && gpx[10] == 255)
        printf("ntpaint: GetDIBits right\n");
    /* a V4 header's BI_BITFIELDS masks: inside the header (decoys after it, the wrong way round) */
    struct { BITMAPV4HEADER h; DWORD decoy[3]; } v4 = { { sizeof(BITMAPV4HEADER), 1, -1, 1, 32, BI_BITFIELDS } };
    v4.h.bV4RedMask = 0xFF0000, v4.h.bV4GreenMask = 0xFF00, v4.h.bV4BlueMask = 0xFF, v4.h.bV4AlphaMask = 0xFF000000;
    v4.decoy[0] = 0xFF, v4.decoy[1] = 0xFF00, v4.decoy[2] = 0xFF0000;
    DWORD v4px = 0xFF336699;
    oc = SelectObject(md, cb);
    StretchDIBits(md, 0, 0, 1, 1, 0, 0, 1, 1, &v4px, (BITMAPINFO *)&v4, DIB_RGB_COLORS, SRCCOPY);
    COLORREF v4c = GetPixel(md, 0, 0);
    SelectObject(md, oc);
    printf("ntpaint: v4 bitfields %06lx\n", v4c);
    WCHAR cn[16];
    int cnl = GetClassNameW(h, cn, 16), cns = GetClassNameW(h, cn, 4);     /* (the short one: "Not", 3) */
    HHOOK hk = SetWindowsHookExW(WH_GETMESSAGE, (HOOKPROC)DefWindowProcW, 0, GetCurrentThreadId());
    BOOL unh = hk && UnhookWindowsHookEx(hk);
    printf("ntpaint: class name %d %d; hook %d %d\n", cnl, cns, hk != 0, unh);
    if (cnl == 8 && cns == 3 && !lstrcmpW(cn, L"Not") && hk && unh)
        printf("ntpaint: GetClassName, hooks right\n");
    xt_main = h;
    xt_ready = CreateEvent(0, TRUE, FALSE, 0);
    HANDLE xth = CreateThread(0, 0, xt_thread, 0, 0, 0);
    if (xth && WaitForSingleObject(xt_ready, 5000) == WAIT_OBJECT_0 && xt_win) {
        LRESULT r1 = SendMessageW(xt_win, WM_USER + 1, 7, 0);
        LRESULT r2 = SendMessageW(xt_win, WM_USER + 2, 5, 0);   /* (105, plus 1) */
        DWORD_PTR r3 = 0;
        LRESULT ok3 = SendMessageTimeoutW(xt_win, WM_USER + 1, 4, 0, SMTO_NORMAL, 2000, &r3);
        BOOL cb1 = SendMessageCallbackW(xt_win, WM_USER + 1, 6, 0, xt_cb, 77);   /* (18, called at our next PeekMessage) */
        BOOL cb2 = SendMessageCallbackW(h, WM_USER + 3, 1, 0, xt_cb, 88);         /* (ours: 101, at once) */
        MSG pm;
        for (int i = 0; i < 100 && !xt_cb_ctx[0]; i++) {
            Sleep(20);
            PeekMessageW(&pm, 0, 0, 0, PM_NOREMOVE);
        }
        printf("ntpaint: send callbacks %d %d: %lu %ld, %lu %ld\n", cb1, cb2, (unsigned long)xt_cb_ctx[0], (long)xt_cb_res[0],
               (unsigned long)xt_cb_ctx[1], (long)xt_cb_res[1]);
        if (cb1 && cb2 && xt_cb_ctx[0] == 77 && xt_cb_res[0] == 18 && xt_cb_ctx[1] == 88 && xt_cb_res[1] == 101)
            printf("ntpaint: send callbacks right\n");
        DWORD_PTR r5 = 0;
        SetLastError(0);
        LRESULT ok5 = SendMessageTimeoutW(xt_win, WM_USER + 5, 0, 0, SMTO_NORMAL, 200, &r5);
        DWORD e5 = GetLastError();
        printf("ntpaint: timeout %ld %lu\n", (long)ok5, (unsigned long)e5);
        if (!ok5 && e5 == ERROR_TIMEOUT)
            printf("ntpaint: send timeout right\n");
        BOOL n4 = SendNotifyMessageW(xt_win, WM_USER + 4, 0, 0);
        DWORD wt = WaitForSingleObject(xth, 5000);
        printf("ntpaint: cross-thread %ld %ld %ld %lu %d back %d end %lu\n", (long)r1, (long)r2, (long)ok3,
               (unsigned long)r3, n4, xt_back, (unsigned long)wt);
        if (r1 == 21 && r2 == 106 && ok3 && r3 == 12 && n4 && xt_back == 2 && wt == WAIT_OBJECT_0)
            printf("ntpaint: cross-thread sends right\n");
    } else
        printf("ntpaint: cross-thread: no worker window\n");
    {                                   /* WS_CLIPCHILDREN; a child within its parent's client area */
        HWND cp = CreateWindowExW(0, L"NotPaint", L"clip", WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN, 220, 0, 200, 150,
                                  0, 0, GetModuleHandleW(0), 0);
        HWND ck = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE, 20, 20, 40, 30, cp, 0, GetModuleHandleW(0), 0);
        HWND co = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE, 150, 100, 100, 100, cp, 0, GetModuleHandleW(0), 0);
        RECT pr;
        GetClientRect(cp, &pr);
        HDC kd = GetDC(ck);
        HBRUSH green = CreateSolidBrush(RGB(0, 200, 0)), blue = CreateSolidBrush(RGB(0, 0, 200));
        RECT kr = { 0, 0, 40, 30 };
        FillRect(kd, &kr, green);
        ReleaseDC(ck, kd);
        HDC pd = GetDC(cp);
        FillRect(pd, &pr, blue);
        COLORREF in = GetPixel(pd, 35, 30), out = GetPixel(pd, 10, 10);
        HDC od = GetDC(co);             /* (it reaches past its parent's client area) */
        RECT orr = { 0, 0, 100, 100 };
        FillRect(od, &orr, green);
        ReleaseDC(co, od);
        COLORREF edge = GetPixel(pd, pr.right - 2, pr.bottom - 2);
        HDC wd = GetWindowDC(cp);
        RECT wr;
        GetWindowRect(cp, &wr);
        POINT cl = { 0, 0 };
        ClientToScreen(cp, &cl);
        COLORREF past = GetPixel(wd, cl.x - wr.left + pr.right - 2, cl.y - wr.top + pr.bottom + 1);   /* (below it: the frame) */
        ReleaseDC(cp, wd);
        ReleaseDC(cp, pd);
        printf("ntpaint: clip children %06lx %06lx; clipped to parent %06lx %06lx\n", (unsigned long)in,
               (unsigned long)out, (unsigned long)edge, (unsigned long)past);
        if (in == RGB(0, 200, 0) && out == RGB(0, 0, 200) && edge == RGB(0, 200, 0) && past != RGB(0, 200, 0))
            printf("ntpaint: children clipped right\n");
        DeleteObject(green);
        DeleteObject(blue);
        DestroyWindow(cp);
    }
    {                                   /* hooks called: WH_CBT (two, chained), WH_CALLWNDPROC(RET), WH_GETMESSAGE, WH_MSGFILTER */
        DWORD me = GetCurrentThreadId();
        hk_cbt_old = SetWindowsHookExW(WH_CBT, cbt_old, 0, me);
        HHOOK hn = SetWindowsHookExW(WH_CBT, cbt_new, 0, me);
        HWND a = CreateWindowExW(0, L"Static", L"fine", WS_POPUP, 0, 0, 10, 10, 0, 0, GetModuleHandleW(0), 0);
        HWND v = CreateWindowExW(0, L"Static", L"veto", WS_POPUP, 0, 0, 10, 10, 0, 0, GetModuleHandleW(0), 0);
        BOOL d = a && DestroyWindow(a);
        HWND mv = CreateWindowExW(0, L"Static", L"moved", WS_POPUP, 0, 0, 10, 10, 0, 0, GetModuleHandleW(0), 0);
        RECT mr = { 0 };
        GetWindowRect(mv, &mr);
        printf("ntpaint: cbt moved %ld,%ld %ldx%ld\n", mr.left, mr.top, mr.right - mr.left, mr.bottom - mr.top);
        if (mv && mr.left == 33 && mr.top == 0 && mr.right - mr.left == 10 && mr.bottom - mr.top == 21)
            printf("ntpaint: cbt moved right\n");
        DestroyWindow(mv);
        hk_create--, hk_create_old--, hk_destroy--;     /* (its own: not counted below) */
        UnhookWindowsHookEx(hn);
        UnhookWindowsHookEx(hk_cbt_old);
        HHOOK c1 = SetWindowsHookExW(WH_CALLWNDPROC, cwp_hook, 0, me);
        HHOOK c2 = SetWindowsHookExW(WH_CALLWNDPROCRET, cwpr_hook, 0, me);
        LRESULT sr = SendMessageW(h, WM_USER + 3, 7, 0);
        UnhookWindowsHookEx(c1);
        UnhookWindowsHookEx(c2);
        HHOOK g = SetWindowsHookExW(WH_GETMESSAGE, getmsg_hook, 0, me);
        PostMessageW(h, WM_USER + 6, 5, 0);
        MSG gm = { 0 };
        BOOL got = PeekMessageW(&gm, h, WM_USER + 6, WM_USER + 6, PM_REMOVE);
        UnhookWindowsHookEx(g);
        HHOOK mf = SetWindowsHookExW(WH_MSGFILTER, msgfilter_hook, 0, me);
        MSG fm = { h, WM_USER + 7, 0, 0 };
        BOOL took = CallMsgFilterW(&fm, 42);
        UnhookWindowsHookEx(mf);
        BOOL after = CallMsgFilterW(&fm, 42);
        printf("ntpaint: hooks: create %d/%d veto %d destroy %d/%d; cwp %d ret %ld (%ld); getmsg %d %lu; filter %d %d %d\n",
               hk_create, hk_create_old, v == 0, d, hk_destroy, hk_cwp, (long)hk_ret, (long)sr, got, (unsigned long)gm.wParam,
               took, hk_msgfilter, after);
        if (hk_create == 2 && hk_create_old == 1 && a && !v && d && hk_destroy == 1 && hk_cwp == 1 && hk_ret == 107 &&
            sr == 107 && got && gm.wParam == 6 && took && hk_msgfilter == 1 && !after)
            printf("ntpaint: hooks called right\n");
    }
    {                                   /* alpha: AlphaBlend (per pixel and constant), a 32-bit icon drawn by its alpha */
        BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), 4, -4, 1, 32, BI_RGB } };
        DWORD *sp;
        HBITMAP sb = CreateDIBSection(0, &bi, DIB_RGB_COLORS, (void **)&sp, 0, 0);
        for (int i = 0; i < 16; i++)    /* (top half: blue, premultiplied, alpha 128; bottom: transparent) */
            sp[i] = i < 8 ? 0x80000080 : 0;
        HDC sd = CreateCompatibleDC(0), dd = CreateCompatibleDC(0);
        HBITMAP db = CreateBitmap(8, 4, 1, 32, 0);
        HGDIOBJ so = SelectObject(sd, sb), dold = SelectObject(dd, db);
        RECT all = { 0, 0, 8, 4 };
        FillRect(dd, &all, GetStockObject(WHITE_BRUSH));
        BLENDFUNCTION px = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA }, half = { AC_SRC_OVER, 0, 128, 0 };
        BOOL b1 = GdiAlphaBlend(dd, 0, 0, 4, 4, sd, 0, 0, 4, 4, px);
        BOOL b2 = GdiAlphaBlend(dd, 4, 0, 4, 4, sd, 0, 0, 4, 4, half);
        COLORREF a1 = GetPixel(dd, 1, 1), a2 = GetPixel(dd, 1, 3), a3 = GetPixel(dd, 5, 3);
        SelectObject(sd, so);
        GdiFlush();
        for (int i = 0; i < 8; i++)     /* (an icon's colours not premultiplied: user32 does it) */
            sp[i] = 0x800000FF;
        HBITMAP mk = CreateBitmap(4, 4, 1, 1, 0);
        ICONINFO ii = { TRUE, 0, 0, mk, sb };
        HICON ic = CreateIconIndirect(&ii);
        FillRect(dd, &all, GetStockObject(WHITE_BRUSH));
        BOOL di = ic && DrawIconEx(dd, 0, 0, ic, 4, 4, 0, 0, DI_NORMAL);
        COLORREF i1 = GetPixel(dd, 1, 1), i2 = GetPixel(dd, 1, 3);
        printf("ntpaint: alpha %d %d %06lx %06lx %06lx; icon %d %06lx %06lx\n", b1, b2, (unsigned long)a1, (unsigned long)a2,
               (unsigned long)a3, di, (unsigned long)i1, (unsigned long)i2);
        /* (blue 128 over white: 127,127,255; the constant 128: the transparent pixels' black half over white) */
        if (b1 && b2 && a1 == RGB(127, 127, 255) && a2 == RGB(255, 255, 255) && a3 == RGB(127, 127, 127) && di &&
            i1 == RGB(127, 127, 255) && i2 == RGB(255, 255, 255))
            printf("ntpaint: alpha right\n");
        if (ic)
            DestroyIcon(ic);
        SelectObject(dd, dold);
        DeleteDC(sd);
        DeleteDC(dd);
        DeleteObject(db);
        DeleteObject(sb);
        DeleteObject(mk);
    }
    {                                   /* WH_CBT refusing: HCBT_ACTIVATE, HCBT_SETFOCUS, HCBT_MINMAX */
        HWND a = CreateWindowExW(0, L"Static", L"a", WS_OVERLAPPEDWINDOW, 0, 0, 50, 50, 0, 0, GetModuleHandleW(0), 0);
        HWND b = CreateWindowExW(0, L"Static", L"b", WS_OVERLAPPEDWINDOW, 0, 0, 50, 50, 0, 0, GetModuleHandleW(0), 0);
        HHOOK hk = SetWindowsHookExW(WH_CBT, cbt_refuse, 0, GetCurrentThreadId());
        SetActiveWindow(a);
        HWND act1 = GetActiveWindow();
        cr_no = b;
        HWND r1 = SetActiveWindow(b);
        HWND act2 = GetActiveWindow();
        HWND r2 = SetFocus(b);
        HWND f2 = GetFocus();
        ShowWindow(b, SW_MINIMIZE);
        BOOL ic1 = IsIconic(b);
        cr_no = 0;
        ShowWindow(b, SW_MINIMIZE);
        BOOL ic2 = IsIconic(b);
        UnhookWindowsHookEx(hk);
        printf("ntpaint: cbt refusing: active %d %d (%d) focus %d %d; minimized %d %d; seen act %d focus %d minmax %d\n",
               act1 == a, act2 == a, r1 == 0, r2 == 0, f2 != b, ic1, ic2, cr_act, cr_focus, cr_minmax);
        if (act1 == a && act2 == a && !r1 && !r2 && f2 != b && !ic1 && ic2 && cr_act >= 2 && cr_focus >= 1 && cr_minmax == 2)
            printf("ntpaint: cbt refusing right\n");
        DestroyWindow(a);
        DestroyWindow(b);
    }
    {                                   /* regions: complex clips (ExcludeClipRect, a combined region), FillRgn, data */
        HDC rd = CreateCompatibleDC(0);
        HBITMAP rb = CreateBitmap(40, 40, 1, 32, 0);
        HGDIOBJ ro = SelectObject(rd, rb);
        RECT all = { 0, 0, 40, 40 };
        HBRUSH red = CreateSolidBrush(RGB(200, 0, 0));
        FillRect(rd, &all, GetStockObject(WHITE_BRUSH));
        int ex = ExcludeClipRect(rd, 10, 10, 20, 20);           /* (a ring: complex) */
        FillRect(rd, &all, red);
        COLORREF ring = GetPixel(rd, 5, 5), hole = GetPixel(rd, 15, 15);
        SelectClipRgn(rd, 0);
        HRGN e = CreateEllipticRgn(0, 0, 40, 40), sq = CreateRectRgn(0, 0, 20, 40), both = CreateRectRgn(0, 0, 0, 0);
        int ck = CombineRgn(both, e, sq, RGN_AND);              /* (the ellipse's left half) */
        FillRect(rd, &all, GetStockObject(WHITE_BRUSH));
        int sk = SelectClipRgn(rd, both);
        FillRect(rd, &all, red);
        COLORREF in = GetPixel(rd, 10, 20), corner = GetPixel(rd, 1, 1), right = GetPixel(rd, 30, 20);
        OffsetClipRgn(rd, 20, 0);                               /* (moved right: the right half's left part) */
        FillRect(rd, &all, GetStockObject(BLACK_BRUSH));
        COLORREF moved = GetPixel(rd, 30, 20);
        SelectClipRgn(rd, 0);
        DWORD nd = GetRegionData(both, 0, 0);
        RECT box;
        int bk = GetRgnBox(both, &box);
        BOOL pin = PtInRegion(both, 10, 20), pout = PtInRegion(both, 1, 1);
        HRGN tri;
        POINT tp[3] = { { 0, 0 }, { 30, 0 }, { 0, 30 } };
        tri = CreatePolygonRgn(tp, 3, ALTERNATE);
        FillRect(rd, &all, GetStockObject(WHITE_BRUSH));
        BOOL fr = FillRgn(rd, tri, red);
        COLORREF tin = GetPixel(rd, 5, 5), tout = GetPixel(rd, 25, 25);
        printf("ntpaint: regions: ring %d %06lx %06lx; ellipse %d %d %06lx %06lx %06lx moved %06lx; data %lu box %d %ld,%ld-%ld,%ld pt %d %d; "
               "polygon %d %06lx %06lx\n", ex, (unsigned long)ring, (unsigned long)hole, ck, sk, (unsigned long)in,
               (unsigned long)corner, (unsigned long)right, (unsigned long)moved, (unsigned long)nd, bk, box.left, box.top,
               box.right, box.bottom, pin, pout, fr, (unsigned long)tin, (unsigned long)tout);
        COLORREF R = RGB(200, 0, 0), W = RGB(255, 255, 255);
        if (ex == COMPLEXREGION && ring == R && hole == W && ck == COMPLEXREGION && sk == COMPLEXREGION && in == R &&
            corner == W && right == CLR_INVALID && moved == 0 && nd > 32 + 16 && bk == COMPLEXREGION && box.left == 0 &&
            box.right == 20 && box.bottom == 40 && pin && !pout && fr && tin == R && tout == W)
            printf("ntpaint: regions right\n");
        SelectObject(rd, ro);
        DeleteObject(rb);
        DeleteDC(rd);
        DeleteObject(red);
        DeleteObject(e);
        DeleteObject(sq);
        DeleteObject(both);
        DeleteObject(tri);
    }
    {                                   /* SaveDC, RestoreDC: colours, clip, the bitmap back */
        HDC sd = CreateCompatibleDC(0);
        HBITMAP b1 = CreateBitmap(10, 10, 1, 32, 0), b2 = CreateBitmap(10, 10, 1, 32, 0);
        HGDIOBJ so = SelectObject(sd, b1);
        SetTextColor(sd, RGB(1, 2, 3));
        int l1 = SaveDC(sd);
        SetTextColor(sd, RGB(4, 5, 6));
        IntersectClipRect(sd, 0, 0, 5, 5);
        SelectObject(sd, b2);
        int l2 = SaveDC(sd);
        SetTextColor(sd, RGB(7, 8, 9));
        BOOL r2 = RestoreDC(sd, -1);
        COLORREF t2 = GetTextColor(sd);
        RECT cb2;
        GetClipBox(sd, &cb2);
        BOOL r1 = RestoreDC(sd, l1);
        COLORREF t1 = GetTextColor(sd);
        RECT cb1;
        GetClipBox(sd, &cb1);
        HGDIOBJ cur = GetCurrentObject(sd, OBJ_BITMAP);
        BOOL bad = RestoreDC(sd, 1);            /* (nothing left kept) */
        printf("ntpaint: savedc %d %d; %d %06lx clip %ld; %d %06lx clip %ld bitmap %d; again %d\n", l1, l2, r2,
               (unsigned long)t2, cb2.right, r1, (unsigned long)t1, cb1.right, cur == b1, bad);
        if (l1 == 1 && l2 == 2 && r2 && t2 == RGB(4, 5, 6) && cb2.right == 5 && r1 && t1 == RGB(1, 2, 3) && cb1.right == 10 &&
            cur == b1 && !bad)
            printf("ntpaint: savedc right\n");
        /* palettes: made, their entries read back and changed, selected, realized (true colour: none) */
        struct { WORD ver, n; PALETTEENTRY e[4]; } lp = { 0x300, 4, { { 1, 2, 3, 0 }, { 10, 20, 30, 0 }, { 255, 0, 0, 0 },
                                                                      { 0, 0, 255, 0 } } };
        HPALETTE pal = CreatePalette((LOGPALETTE *)&lp);
        PALETTEENTRY got[4] = { 0 };
        UINT ng = pal ? GetPaletteEntries(pal, 1, 4, got) : 0, cnt = pal ? GetPaletteEntries(pal, 0, 0, 0) : 0;
        PALETTEENTRY nw = { 9, 8, 7, 0 };
        UINT ns = pal ? SetPaletteEntries(pal, 3, 1, &nw) : 0;
        PALETTEENTRY back = { 0 };
        GetPaletteEntries(pal, 3, 1, &back);
        HPALETTE old = SelectPalette(sd, pal, FALSE);
        UINT real = RealizePalette(sd);
        HGDIOBJ curp = GetCurrentObject(sd, OBJ_PAL);
        HPALETTE again = SelectPalette(sd, old, FALSE);
        printf("ntpaint: palette %d got %u (%d %d) count %u set %u (%d) old %d real %u cur %d again %d\n", pal != 0, ng,
               got[0].peGreen, got[2].peBlue, cnt, ns, back.peRed, old == GetStockObject(DEFAULT_PALETTE), real,
               curp == pal, again == pal);
        if (pal && ng == 3 && got[0].peGreen == 20 && got[2].peBlue == 255 && cnt == 4 && ns == 1 && back.peRed == 9 &&
            old == GetStockObject(DEFAULT_PALETTE) && real != GDI_ERROR && curp == pal && again == pal)
            printf("ntpaint: palette right\n");
        DeleteObject(pal);
        /* a monochrome pattern brush: its colours the DC's when PatBlt was called (even if set back right after,
           before the batch went), its pattern from the brush origin */
        {
            static WORD chk[8] = { 0xaaaa, 0x5555, 0xaaaa, 0x5555, 0xaaaa, 0x5555, 0xaaaa, 0x5555 };
            HDC pd = CreateCompatibleDC(0);
            HBITMAP pb = CreateCompatibleBitmap(GetDC(0), 16, 8), pob = (HBITMAP)SelectObject(pd, pb);
            HBITMAP mono = CreateBitmap(8, 8, 1, 1, chk);
            HBRUSH hb = CreatePatternBrush(mono), obr = (HBRUSH)SelectObject(pd, hb);
            COLORREF ot = SetTextColor(pd, 0x02000080), ob = SetBkColor(pd, RGB(0, 200, 0));
            PatBlt(pd, 0, 0, 8, 8, PATCOPY);
            SetBrushOrgEx(pd, 1, 0, 0);
            PatBlt(pd, 8, 0, 8, 8, PATCOPY);
            SetTextColor(pd, ot), SetBkColor(pd, ob);
            COLORREF p00 = GetPixel(pd, 0, 0), p10 = GetPixel(pd, 1, 0), q8 = GetPixel(pd, 8, 0);
            printf("ntpaint: pattern %06lx %06lx shifted %06lx\n", p00, p10, q8);
            if (p00 == RGB(0, 200, 0) && p10 == RGB(128, 0, 0) && q8 == RGB(128, 0, 0))
                printf("ntpaint: pattern colours right\n");
            SelectObject(pd, obr), SelectObject(pd, pob);
            DeleteObject(hb), DeleteObject(mono), DeleteObject(pb), DeleteDC(pd);
        }
        SelectObject(sd, so);
        DeleteDC(sd);
        DeleteObject(b1);
        DeleteObject(b2);
    }
    {                                   /* GetDCEx's flags; an ancestor's WS_CLIPSIBLINGS */
        HWND P = CreateWindowExW(0, L"NotPaint", L"dcx", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 220, 0, 200, 150, 0, 0,
                                 GetModuleHandleW(0), 0);
        HWND K = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE, 20, 20, 40, 30, P, 0, GetModuleHandleW(0), 0);
        HWND A = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 10, 80, 60, 40, P, 0, GetModuleHandleW(0), 0);
        HWND B = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 40, 90, 60, 40, P, 0, GetModuleHandleW(0), 0);
        HWND C = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE, 0, 0, 60, 40, A, 0, GetModuleHandleW(0), 0);
        HWND D = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE, 0, 0, 60, 40, B, 0, GetModuleHandleW(0), 0);
        MSG pm;
        UpdateWindow(P);
        int drained = 0;
        while (PeekMessageW(&pm, 0, 0, 0, PM_REMOVE) && drained++ < 2000) {
            if (drained > 1990)
                printf("ntpaint: dcx: message %#x to %p (%s) never ends\n", pm.message, (void *)pm.hwnd,
                       pm.hwnd == P ? "the window" : "another");
            DispatchMessageW(&pm);
        }
        HBRUSH gr = CreateSolidBrush(RGB(0, 200, 0)), bl = CreateSolidBrush(RGB(0, 0, 200)), rd = CreateSolidBrush(RGB(200, 0, 0)),
               ye = CreateSolidBrush(RGB(200, 200, 0));
        RECT all = { 0, 0, 200, 150 };
        HDC d1 = GetDC(P);
        FillRect(d1, &all, gr);
        ReleaseDC(P, d1);
        HDC d2 = GetDCEx(P, 0, DCX_CLIPCHILDREN);
        FillRect(d2, &all, bl);
        ReleaseDC(P, d2);
        POINT org = { 0, 0 };
        ClientToScreen(P, &org);
        HRGN ir = CreateRectRgn(org.x + 100, org.y + 50, org.x + 120, org.y + 70);
        HDC d3 = GetDCEx(P, ir, DCX_INTERSECTRGN | DCX_CLIPCHILDREN);
        SelectClipRgn(d3, 0);           /* (its own clip only: the GetDCEx region stays) */
        FillRect(d3, &all, rd);
        ReleaseDC(P, d3);
        HWND upper = GetWindow(A, GW_HWNDPREV) == B ? B : A, lowc = upper == B ? C : D;
        HDC d4 = GetDC(lowc);
        RECT ca = { 0, 0, 60, 40 };
        FillRect(d4, &ca, ye);
        ReleaseDC(lowc, d4);
        HDC pd = GetDCEx(P, 0, 0);
        COLORREF kid = GetPixel(pd, 35, 30), out = GetPixel(pd, 10, 10), rin = GetPixel(pd, 110, 60), rout = GetPixel(pd, 90, 60);
        COLORREF lap = GetPixel(pd, 55, 105), own = upper == B ? GetPixel(pd, 20, 85) : GetPixel(pd, 90, 100);
        ReleaseDC(P, pd);
        printf("ntpaint: dcx: children %06lx %06lx; region %06lx %06lx; ancestor's siblings %06lx %06lx\n", (unsigned long)kid,
               (unsigned long)out, (unsigned long)rin, (unsigned long)rout, (unsigned long)lap, (unsigned long)own);
        if (kid == RGB(0, 200, 0) && out == RGB(0, 0, 200) && rin == RGB(200, 0, 0) && rout == RGB(0, 0, 200) &&
            lap != RGB(200, 200, 0) && own == RGB(200, 200, 0))
            printf("ntpaint: dcx right\n");
        (void)K;
        DestroyWindow(P);
        DeleteObject(gr);
        DeleteObject(bl);
        DeleteObject(rd);
        DeleteObject(ye);
    }
    if (v4c == RGB(0x33, 0x66, 0x99))
        printf("ntpaint: V4 headers' masks right\n");
    DeleteObject(cb);
    DeleteDC(md);
    DeleteObject(ds);
    if (argc > 1) {
        printf("ntpaint: holding the window %d s\n", atoi(argv[1]));
        Sleep(1000 * (DWORD)atoi(argv[1]));
    }
    DestroyWindow(h);
    /* a 32-bit DIB section keeps the alpha bytes drawn into it: StretchDIBits' SRCCOPY puts them, the client reads
       them in its own bits (comctl32's image lists so: icons were black squares) */
    {
        BITMAPINFO bi = { { sizeof bi.bmiHeader, 4, -4, 1, 32, BI_RGB } };
        DWORD src[16], *dst;
        for (int i = 0; i < 16; i++)
            src[i] = (i & 1) ? 0x80402010u : 0xFF00FF00u;
        HBITMAP sec = CreateDIBSection(0, &bi, DIB_RGB_COLORS, (void **)&dst, 0, 0);
        HDC m = CreateCompatibleDC(0);
        HGDIOBJ old = SelectObject(m, sec);
        StretchDIBits(m, 0, 0, 4, 4, 0, 0, 4, 4, src, &bi, DIB_RGB_COLORS, SRCCOPY);
        GdiFlush();
        DWORD a1 = dst[1], a2 = dst[2];
        PatBlt(m, 0, 0, 1, 1, BLACKNESS);           /* (another call: the alpha stays across the round trips) */
        GdiFlush();
        DWORD b1 = dst[1];
        SelectObject(m, old);
        DeleteDC(m);
        DeleteObject(sec);
        /* the same from a V4 header with BI_BITFIELDS, the standard masks (comctl32's toolbar strips) */
        BITMAPV4HEADER v4 = { sizeof v4, 4, -4, 1, 32, BI_BITFIELDS };
        v4.bV4RedMask = 0xFF0000, v4.bV4GreenMask = 0xFF00, v4.bV4BlueMask = 0xFF, v4.bV4AlphaMask = 0xFF000000u;
        HBITMAP sec2 = CreateDIBSection(0, &bi, DIB_RGB_COLORS, (void **)&dst, 0, 0);
        HDC m2 = CreateCompatibleDC(0);
        HGDIOBJ old2 = SelectObject(m2, sec2);
        StretchDIBits(m2, 0, 0, 4, 4, 0, 0, 4, 4, src, (BITMAPINFO *)&v4, DIB_RGB_COLORS, SRCCOPY);
        GdiFlush();
        DWORD c1 = dst[1];
        SelectObject(m2, old2);
        DeleteDC(m2);
        DeleteObject(sec2);
        if (a1 == 0x80402010u && a2 == 0xFF00FF00u && b1 == 0x80402010u && c1 == 0x80402010u)
            printf("ntpaint: DIB section alpha kept\n");
        else
            printf("ntpaint: DIB section alpha %08lx %08lx %08lx v4 %08lx\n", a1, a2, b1, c1);
    }
    {
        /* a bitmap deleted while selected lives on till it is let go (comctl32's image lists: saturate_image) */
        BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), 4, -4, 1, 32, BI_RGB } };
        DWORD *p, *q;
        HDC m = CreateCompatibleDC(0), n = CreateCompatibleDC(0);
        HBITMAP s1 = CreateDIBSection(0, &bi, DIB_RGB_COLORS, (void **)&p, 0, 0);
        HBITMAP s2 = CreateDIBSection(0, &bi, DIB_RGB_COLORS, (void **)&q, 0, 0);
        HGDIOBJ o1 = SelectObject(m, s1), o2 = SelectObject(n, s2);
        for (int i = 0; i < 16; i++)
            p[i] = 0x123456;
        BOOL del = DeleteObject(s1);
        BitBlt(n, 0, 0, 4, 4, m, 0, 0, SRCCOPY);
        GdiFlush();
        DWORD got = q[5];
        HGDIOBJ back = SelectObject(m, o1);
        BOOL gone = !GetObjectType(s1);
        SelectObject(n, o2);
        DeleteDC(m);
        DeleteDC(n);
        DeleteObject(s2);
        if (del && got == 0x123456 && back == s1 && gone)
            printf("ntpaint: a selected bitmap deleted lives till let go\n");
        else
            printf("ntpaint: selected bitmap deleted: %d %08lx %d %d\n", del, got, back == s1, gone);
    }
    {
        WNDCLASSW uc = { 0, upproc, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"NtpUpd" };
        RegisterClassW(&uc);
        HBRUSH red = CreateSolidBrush(RGB(200, 0, 0)), blue = CreateSolidBrush(RGB(0, 0, 200));
        up_brush = red;
        HWND u = CreateWindowExW(0, L"NtpUpd", L"upd", WS_POPUP | WS_VISIBLE, 0, 0, 100, 80, 0, 0, GetModuleHandleW(0), 0);
        UpdateWindow(u);
        up_brush = blue;
        RECT ir = { 10, 10, 30, 30 };
        InvalidateRect(u, &ir, FALSE);
        UpdateWindow(u);
        HDC ud = GetDC(u);
        COLORREF in = GetPixel(ud, 15, 15), out = GetPixel(ud, 50, 50);
        ReleaseDC(u, ud);
        DestroyWindow(u);
        if (in == RGB(0, 0, 200) && out == RGB(200, 0, 0))
            printf("ntpaint: BeginPaint clipped to the update area\n");
        else
            printf("ntpaint: update clip: %06lx %06lx\n", in, out);
    }
    {   /* the screen as a source: top-level windows composed, the upper over the lower */
        HWND g1 = CreateWindowExW(0, L"Static", L"", WS_POPUP | WS_VISIBLE, 500, 300, 40, 40, 0, 0, GetModuleHandleW(0), 0);
        HWND g2 = CreateWindowExW(0, L"Static", L"", WS_POPUP | WS_VISIBLE, 520, 320, 40, 40, 0, 0, GetModuleHandleW(0), 0);
        HBRUSH gb = CreateSolidBrush(RGB(0, 160, 0)), rb = CreateSolidBrush(RGB(160, 0, 0));
        RECT fr = { 0, 0, 40, 40 };
        HDC d1 = GetDC(g1), d2 = GetDC(g2);
        FillRect(d1, &fr, gb);
        FillRect(d2, &fr, rb);
        ReleaseDC(g1, d1);
        ReleaseDC(g2, d2);
        HDC sd = GetDC(0), md = CreateCompatibleDC(sd);
        HBITMAP mb = CreateCompatibleBitmap(sd, 60, 60);
        HGDIOBJ mo = SelectObject(md, mb);
        BitBlt(md, 0, 0, 60, 60, sd, 500, 300, SRCCOPY);
        COLORREF lo = GetPixel(md, 5, 5), hi = GetPixel(md, 30, 30), hi2 = GetPixel(md, 55, 55);
        SelectObject(md, mo);
        DeleteObject(mb);
        DeleteDC(md);
        ReleaseDC(0, sd);
        DestroyWindow(g2);
        DestroyWindow(g1);
        if (lo == RGB(0, 160, 0) && hi == RGB(160, 0, 0) && hi2 == RGB(160, 0, 0))
            printf("ntpaint: the screen read composed\n");
        else
            printf("ntpaint: screen read %06lx %06lx %06lx\n", lo, hi, hi2);
    }
    {   /* the shell window, PaintDesktop, a window region taken, the minimized metrics */
        HWND sh = CreateWindowExW(0, L"Static", L"", WS_POPUP | WS_VISIBLE, 600, 300, 30, 30, 0, 0, GetModuleHandleW(0), 0);
        HWND other = CreateWindowExW(0, L"Static", L"", WS_POPUP, 0, 0, 10, 10, 0, 0, GetModuleHandleW(0), 0);
        BOOL s1 = SetShellWindow(sh), s2 = SetShellWindow(other);
        HWND got = GetShellWindow();
        HDC sd = GetDC(sh);
        BOOL pd = PaintDesktop(sd);
        COLORREF px = GetPixel(sd, 10, 10);
        ReleaseDC(sh, sd);
        int rg = SetWindowRgn(other, CreateRectRgn(0, 0, 5, 5), FALSE);
        MINIMIZEDMETRICS mm = { sizeof mm };
        BOOL sp = SystemParametersInfoW(SPI_GETMINIMIZEDMETRICS, sizeof mm, &mm, 0);
        DestroyWindow(sh);
        HWND after = GetShellWindow();
        DestroyWindow(other);
        printf("ntpaint: shell %d %d %d %p; desktop %d %06lx/%06lx; rgn %d; minimized %d %d\n", s1, s2, got == sh, after, pd, px,
               GetSysColor(COLOR_BACKGROUND), rg, sp, mm.iWidth);
        if (s1 && !s2 && got == sh && !after && pd && px == GetSysColor(COLOR_BACKGROUND) && rg && sp && mm.iWidth == 160)
            printf("ntpaint: shell window, desktop paint, window region, minimized metrics right\n");
    }
    {   /* icon spacing: an icon and two lines of its title (the UI face's) fit; SPI's spacing the same */
        LOGFONTW lf;
        SystemParametersInfoW(SPI_GETICONTITLELOGFONT, sizeof lf, &lf, 0);
        HFONT f = CreateFontIndirectW(&lf);
        HDC d = GetDC(0);
        HGDIOBJ of = SelectObject(d, f);
        TEXTMETRICW tm;
        GetTextMetricsW(d, &tm);
        SelectObject(d, of);
        ReleaseDC(0, d);
        DeleteObject(f);
        int vs = 0, hs = 0;
        SystemParametersInfoW(SPI_ICONVERTICALSPACING, 0, &vs, 0);
        SystemParametersInfoW(SPI_ICONHORIZONTALSPACING, 0, &hs, 0);
        int cy = GetSystemMetrics(SM_CYICONSPACING), cx = GetSystemMetrics(SM_CXICONSPACING);
        printf("ntpaint: icon spacing %d x %d (spi %d x %d), title line %ld\n", cx, cy, hs, vs, tm.tmHeight);
        if (cy >= 4 + GetSystemMetrics(SM_CYICON) + 4 + 2 * tm.tmHeight && cx >= 75 && vs == cy && hs == cx)
            printf("ntpaint: icon spacing fits two title lines\n");
    }
    {   /* EnumDisplayMonitors: the one, the screen; none for an area off it. The task manager's window kept */
        BOOL e1 = EnumDisplayMonitors(0, 0, mon_cb, 0);
        int n1 = mon_n;
        RECT r1 = mon_r, off = { -100, -100, -50, -50 };
        mon_n = 0;
        BOOL e2 = EnumDisplayMonitors(0, &off, mon_cb, 0);
        HMODULE u = GetModuleHandleW(L"user32.dll");
        BOOL (WINAPI *set_tm)(HWND) = (void *)GetProcAddress(u, "SetTaskmanWindow");
        HWND (WINAPI *get_tm)(void) = (void *)GetProcAddress(u, "GetTaskmanWindow");
        HWND t = CreateWindowExW(0, L"Static", L"", WS_POPUP, 0, 0, 10, 10, 0, 0, GetModuleHandleW(0), 0);
        int tm = set_tm && get_tm && set_tm(t) && get_tm() == t;
        if (set_tm)
            set_tm(0);
        DestroyWindow(t);
        printf("ntpaint: monitors %d %d %ld,%ld-%ld,%ld; %d %d; taskman %d\n", e1, n1, r1.left, r1.top, r1.right, r1.bottom, e2, mon_n, tm);
        if (e1 && n1 == 1 && r1.left == 0 && r1.top == 0 && r1.right == GetSystemMetrics(SM_CXSCREEN) &&
            r1.bottom == GetSystemMetrics(SM_CYSCREEN) && e2 && mon_n == 0 && tm)
            printf("ntpaint: monitors enumerated, task manager window kept\n");
    }
    {   /* SetWindowRgn: an ellipse; GetWindowRgn's copy (window coordinates) after a move; hit tests keep to it (a
           corner not the child's); none again */
        HWND h = CreateWindowExW(0, L"Static", L"Shaped in NOT", WS_POPUP | WS_VISIBLE, 200, 150, 100, 80, 0, 0,
                                 GetModuleHandleW(0), 0);
        HWND k = CreateWindowExW(0, L"Static", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 80, h, 0, GetModuleHandleW(0), 0);
        HRGN e = CreateEllipticRgn(0, 0, 100, 80), ke = CreateEllipticRgn(0, 0, 100, 80);
        BOOL s1 = SetWindowRgn(h, e, TRUE), s2 = SetWindowRgn(k, ke, FALSE);
        SetWindowPos(h, 0, 230, 190, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        HRGN q = CreateRectRgn(0, 0, 0, 0);
        int kind = GetWindowRgn(h, q);
        RECT b = { 0 };
        GetRgnBox(q, &b);
        BOOL in = PtInRegion(q, 50, 40), corner = PtInRegion(q, 2, 2);
        HWND at_mid = WindowFromPoint((POINT){ 280, 230 }), at_corner = ChildWindowFromPoint(h, (POINT){ 2, 2 }),
             at_cmid = ChildWindowFromPoint(h, (POINT){ 50, 40 });
        BOOL s3 = SetWindowRgn(h, 0, TRUE);
        int after = GetWindowRgn(h, q);
        DeleteObject(q);
        DestroyWindow(h);
        printf("ntpaint: window region %d %d %d %ld,%ld-%ld,%ld %d %d; %d %d %d; %d %d\n", s1, s2, kind, b.left, b.top,
               b.right, b.bottom, in, corner, at_mid == k, at_corner == h, at_cmid == k, s3, after);
        if (s1 && s2 && kind == COMPLEXREGION && b.left == 0 && b.top == 0 && b.right == 100 && b.bottom == 80 && in &&
            !corner && at_mid == k && at_corner == h && at_cmid == k && s3 && after == ERROR)
            printf("ntpaint: window region kept, hit tests keep to it\n");
    }
    {   /* children over a parent without WS_CLIPCHILDREN: painted after it (UpdateWindow of the child from the
           parent's WM_PAINT waits for it), and again when only the parent is invalidated */
        WNDCLASSW pc = { 0, oc_parent, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"NotOverParent" },
                  kc = { 0, oc_kid, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"NotOverKid" };
        RegisterClassW(&pc);
        RegisterClassW(&kc);
        HWND p = CreateWindowExW(0, L"NotOverParent", L"over", WS_POPUP, 300, 300, 120, 80, 0, 0, GetModuleHandleW(0), 0);
        oc_child = CreateWindowExW(0, L"NotOverKid", L"", WS_CHILD | WS_VISIBLE, 10, 10, 50, 20, p, 0, GetModuleHandleW(0), 0);
        ShowWindow(p, SW_SHOWNOACTIVATE);
        MSG pm;
        for (int i = 0; i < 5; i++) {
            while (PeekMessageW(&pm, 0, 0, 0, PM_REMOVE))
                DispatchMessageW(&pm);
            Sleep(10);
        }
        HDC d = GetDC(p);
        COLORREF k1 = GetPixel(d, 20, 15), o1 = GetPixel(d, 100, 60);
        InvalidateRect(p, 0, TRUE);
        for (int i = 0; i < 5; i++) {
            while (PeekMessageW(&pm, 0, 0, 0, PM_REMOVE))
                DispatchMessageW(&pm);
            Sleep(10);
        }
        COLORREF k2 = GetPixel(d, 20, 15);
        ReleaseDC(p, d);
        DestroyWindow(p);
        printf("ntpaint: over children %06lx %06lx; again %06lx\n", k1, o1, k2);
        if (k1 == RGB(200, 0, 0) && o1 == RGB(255, 255, 255) && k2 == RGB(200, 0, 0))
            printf("ntpaint: children painted after a parent that covers them\n");
    }
    {   /* a WS_EX_TRANSPARENT child is not clipped out of its WS_CLIPCHILDREN parent's painting (msconfig's group
           boxes over its pages); an ordinary one is */
        WNDCLASSW pc = { 0, tr_parent, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"NotTrParent" },
                  kc = { 0, tr_none, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"NotTrKid" };
        RegisterClassW(&pc);
        RegisterClassW(&kc);
        HWND p = CreateWindowExW(0, L"NotTrParent", L"tr", WS_POPUP | WS_CLIPCHILDREN, 300, 300, 120, 80, 0, 0,
                                 GetModuleHandleW(0), 0);
        CreateWindowExW(WS_EX_TRANSPARENT, L"NotTrKid", L"", WS_CHILD | WS_VISIBLE, 5, 5, 40, 40, p, 0, GetModuleHandleW(0), 0);
        CreateWindowExW(0, L"NotTrKid", L"", WS_CHILD | WS_VISIBLE, 60, 5, 40, 40, p, 0, GetModuleHandleW(0), 0);
        ShowWindow(p, SW_SHOWNOACTIVATE);
        MSG pm;
        for (int i = 0; i < 5; i++) {
            while (PeekMessageW(&pm, 0, 0, 0, PM_REMOVE))
                DispatchMessageW(&pm);
            Sleep(10);
        }
        HDC d = GetDC(p);
        COLORREF in_tr = GetPixel(d, 20, 20), in_plain = GetPixel(d, 80, 20), out = GetPixel(d, 110, 70);
        ReleaseDC(p, d);
        DestroyWindow(p);
        printf("ntpaint: transparent child %06lx, plain %06lx, parent %06lx\n", in_tr, in_plain, out);
        if (in_tr == RGB(200, 0, 0) && in_plain != RGB(200, 0, 0) && out == RGB(200, 0, 0))
            printf("ntpaint: transparent children painted over by their parent\n");
    }
    printf("ntpaint: done\n");
    return 0;
}

/* NNT's win32k (ticket 0084, M4): painting. A visible window, its class
   background white (COLOR_WINDOW): UpdateWindow sends WM_PAINT, whose
   BeginPaint erases (WM_ERASEBKGND: DefWindowProc fills the class brush)
   and whose handler fills a red rectangle with a brush of its own
   (FillRect: gdi32's batched PatBlt). Then the pixels read back through
   gdi32 (GetPixel on a GetDC): white, red, white at the edges. Nothing
   needs a display: the window's pixels are NNT's. "ntpaint.exe N": the
   window kept N seconds before it goes (tools/nntxtest.sh: a screenshot).
     x86_64-w64-mingw32-gcc -O2 -o ntpaint.exe ntpaint.c -luser32 -lgdi32 -lkernel32 */
#include <windows.h>
#include <stdio.h>

static int paints, erases;

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_ERASEBKGND)
        erases++;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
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

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"NntPaint";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc))
        return 1;
    HWND h = CreateWindowExW(0, L"NntPaint", L"paint", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 200, 150, 0, 0,
                             wc.hInstance, 0);
    if (!h)
        return 1;
    printf("ntpaint: window %s\n", IsWindowVisible(h) ? "visible" : "hidden");
    UpdateWindow(h);
    if (paints == 1 && erases == 1)
        printf("ntpaint: WM_PAINT and WM_ERASEBKGND once each\n");
    else
        printf("ntpaint: %d paints, %d erases\n", paints, erases);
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
    if (argc > 1) {
        printf("ntpaint: holding the window %d s\n", atoi(argv[1]));
        Sleep(1000 * (DWORD)atoi(argv[1]));
    }
    DestroyWindow(h);
    printf("ntpaint: done\n");
    return 0;
}

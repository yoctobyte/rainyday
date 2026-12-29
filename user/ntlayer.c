/* ntlayer: UpdateLayeredWindow (NOT's NtUserUpdateLayeredWindow, 0234: Qt 6 flushes a frameless window so, and
   Audacity 4's stayed black). A WS_EX_LAYERED popup given a 64x48 picture, left half red, right half green
   (premultiplied, opaque), moved to (40, 40) and sized by the call itself; then its rectangle and two pixels
   (GetPixel on its DC: NOT's, which composes layered windows opaque into it; Windows' DC of one has no picture). Prints "ntlayer: rect 40,40 64x48, left 0000ff, right 00ff00: right" (else wrong) */
#include <windows.h>
#include <stdio.h>

int main(void)
{
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(0);
    wc.lpszClassName = "ntlayer";
    RegisterClassA(&wc);
    HWND w = CreateWindowExA(WS_EX_LAYERED | WS_EX_TOOLWINDOW, "ntlayer", "ntlayer", WS_POPUP, 0, 0, 10, 10, 0, 0, wc.hInstance, 0);
    ShowWindow(w, SW_SHOWNOACTIVATE);

    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), 64, -48, 1, 32, BI_RGB, 0, 0, 0, 0, 0 }, { { 0 } } };
    UINT32 *px = 0;
    HDC mem = CreateCompatibleDC(0);
    HBITMAP bm = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, (void **)&px, 0, 0);
    for (int y = 0; y < 48; y++)
        for (int x = 0; x < 64; x++)
            px[y * 64 + x] = x < 32 ? 0xFFFF0000u : 0xFF00FF00u;   /* (ARGB: red, green) */
    HGDIOBJ old = SelectObject(mem, bm);
    POINT dst = { 40, 40 }, src = { 0, 0 };
    SIZE size = { 64, 48 };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    BOOL r = UpdateLayeredWindow(w, 0, &dst, &size, mem, &src, 0, &bf, ULW_ALPHA);

    RECT rw;
    GetWindowRect(w, &rw);
    HDC dc = GetDC(w);
    COLORREF left = GetPixel(dc, 10, 10), right = GetPixel(dc, 50, 30);
    ReleaseDC(w, dc);
    int ok = r && rw.left == 40 && rw.top == 40 && rw.right - rw.left == 64 && rw.bottom - rw.top == 48 &&
             left == RGB(255, 0, 0) && right == RGB(0, 255, 0);
    printf("ntlayer: rect %ld,%ld %ldx%ld, left %06lx, right %06lx: %s\n", rw.left, rw.top, rw.right - rw.left,
           rw.bottom - rw.top, (unsigned long)left, (unsigned long)right, ok ? "right" : "wrong");
    SelectObject(mem, old);
    DeleteObject(bm);
    DeleteDC(mem);
    DestroyWindow(w);
    return !ok;
}

/* A Win16 GUI program (ticket 0218), built by Open Watcom (tools/win16-check.sh WIN16_GUI=1): a window with text,
   closed by its own timer after 4 s; OUT.TXT in its current directory then says "WIN16_GUI" once it was painted
   and the rectangle's border reads back black ("WIN16_NOPIXEL colour": not; "WIN16_NOPAINT": no WM_PAINT). NOT runs it through otvdm. */
#include <windows.h>

static int painted;
static DWORD border = 0xFFFFFFFFUL;      /* (the rectangle's border, read back after the paint: black) */

long FAR PASCAL WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    PAINTSTRUCT ps;
    HDC dc;
    static char text[] = "Win16 on NOT";
    switch (m) {
    case WM_PAINT:
        dc = BeginPaint(w, &ps);
        TextOut(dc, 20, 20, text, sizeof text - 1);
        Rectangle(dc, 20, 50, 220, 120);
        EndPaint(w, &ps);
        painted = 1;
        dc = GetDC(w);
        border = GetPixel(dc, 20, 80);
        ReleaseDC(w, dc);
        return 0;
    case WM_TIMER:
        KillTimer(w, 1);
        DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(w, m, wp, lp);
}

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    WNDCLASS wc;
    MSG msg;
    HWND w;
    HFILE f;
    (void)cmd;
    if (!prev) {
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = WndProc;
        wc.cbClsExtra = wc.cbWndExtra = 0;
        wc.hInstance = inst;
        wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = GetStockObject(WHITE_BRUSH);
        wc.lpszMenuName = NULL;
        wc.lpszClassName = "Win16Gui";
        if (!RegisterClass(&wc))
            return 1;
    }
    w = CreateWindow("Win16Gui", "Win16 on NOT", WS_OVERLAPPEDWINDOW, 40, 40, 320, 200, NULL, NULL, inst, NULL);
    if (!w)
        return 2;
    ShowWindow(w, show);
    UpdateWindow(w);
    SetTimer(w, 1, 4000, NULL);
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    f = _lcreat("OUT.TXT", 0);
    if (f != HFILE_ERROR) {
        char m[40];
        if (painted && border == 0)
            lstrcpy(m, "WIN16_GUI");
        else if (painted)
            wsprintf(m, "WIN16_NOPIXEL %08lx", border);
        else
            lstrcpy(m, "WIN16_NOPAINT");
        _lwrite(f, m, lstrlen(m));
        _lclose(f);
    }
    return 0;
}

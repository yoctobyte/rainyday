/* NNT's win32k (ticket 0084, M4): input. A window that says what reaches
   it: button presses and releases (client coordinates, whether it has the
   focus, and the capture: SetCapture, ReleaseCapture), keys (WM_KEYDOWN, and WM_CHAR through
   TranslateMessage), its moves (WM_MOVE: a drag on the caption) and its
   SystemParametersInfo (the work area, the menu font), SetCursorPos/GetCursorPos,
   sizes (WM_SIZE: maximized by its button, restored by the host's window
   manager, sized by its corner, minimized by its button, restored) and its
   end (the close button: WM_SYSCOMMAND SC_CLOSE, WM_CLOSE, WM_DESTROY).
   The input comes from the display helper (rulswtest: nnt-ppm's input file).
     x86_64-w64-mingw32-gcc -O2 -o ntinput.exe ntinput.c -luser32 -lgdi32 -lkernel32 */
#include <windows.h>
#include <stdio.h>

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_LBUTTONDOWN:
        SetCapture(h);
        printf("ntinput: down %d %d focus %s capture %s\n", (short)LOWORD(l), (short)HIWORD(l),
               GetFocus() == h ? "yes" : "no", GetCapture() == h ? "yes" : "no");
        return 0;
    case WM_LBUTTONUP:
        ReleaseCapture();
        printf("ntinput: up %d %d capture %s\n", (short)LOWORD(l), (short)HIWORD(l), GetCapture() ? "kept" : "released");
        return 0;
    case WM_KEYDOWN:
        printf("ntinput: keydown %x\n", (unsigned)w);
        return 0;
    case WM_CHAR:
        printf("ntinput: char %c\n", (char)w);
        return 0;
    case WM_TIMER: {                    /* (SetTimer's: three, then killed) */
        static int n;
        if (w == 7 && ++n == 3) {
            KillTimer(h, 7);
            printf("ntinput: timer 7 three times, killed\n");
        }
        return 0;
    }
    case WM_ACTIVATEAPP:
        printf("ntinput: activateapp %d\n", (int)w);
        break;
    case WM_ACTIVATE:
        printf("ntinput: activate %d\n", (int)LOWORD(w));
        break;                          /* (DefWindowProc: the focus) */
    case WM_SETFOCUS:
        printf("ntinput: setfocus\n");
        return 0;
    case WM_KILLFOCUS:
        printf("ntinput: killfocus\n");
        return 0;
    case WM_LBUTTONDBLCLK:
        printf("ntinput: dblclk %d %d\n", (short)LOWORD(l), (short)HIWORD(l));
        return 0;
    case WM_MOUSEWHEEL:
        printf("ntinput: wheel %d\n", (short)HIWORD(w));
        return 0;
    case WM_MOVE:
        printf("ntinput: moved %d %d\n", (short)LOWORD(l), (short)HIWORD(l));
        return 0;
    case WM_SIZE:
        printf("ntinput: size %u %d %d\n", (unsigned)w, (short)LOWORD(l), (short)HIWORD(l));
        if (w == SIZE_MAXIMIZED) {      /* (the client within the work area: a host's panels left alone) */
            RECT wa, c;
            POINT br;
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
            GetClientRect(h, &c);
            br.x = c.right, br.y = c.bottom;
            ClientToScreen(h, &br);
            printf("ntinput: maximized within the work area %s\n", br.x <= wa.right && br.y <= wa.bottom ? "yes" : "no");
        }
        return 0;
    case WM_CLOSE:
        printf("ntinput: close\n");
        break;                          /* (DefWindowProc: DestroyWindow) */
    case WM_DESTROY:
        printf("ntinput: destroy\n");
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void CALLBACK timer_proc(HWND h, UINT m, UINT_PTR id, DWORD t)
{
    (void)h, (void)t;
    static int once;
    if (m == WM_TIMER && !once++) {
        KillTimer(0, id);
        printf("ntinput: timer procedure called\n");
    }
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.style = CS_DBLCLKS;
    wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_IBEAM);  /* (the host's text cursor over its client) */
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"NntInput";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc))
        return 1;
    HWND h = CreateWindowExW(0, L"NntInput", L"Input in NNT", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 300, 200, 0, 0,
                             wc.hInstance, 0);
    if (!h)
        return 1;
    UpdateWindow(h);
    RECT wa;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0))
        printf("ntinput: workarea %ld %ld %ld %ld\n", wa.left, wa.top, wa.right, wa.bottom);
    NONCLIENTMETRICSW ncm = { sizeof ncm };
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0))
        printf("ntinput: menu font %ls %ld\n", ncm.lfMenuFont.lfFaceName, ncm.lfMenuFont.lfHeight);
    printf("ntinput: cursor %s, the class's %s, shared %s\n", wc.hCursor ? "loaded" : "none",
           (HCURSOR)GetClassLongPtrW(h, GCLP_HCURSOR) == wc.hCursor ? "it" : "another",
           LoadCursorW(0, (LPCWSTR)IDC_IBEAM) == wc.hCursor ? "yes" : "no");
    POINT pt;
    if (SetCursorPos(33, 44) && GetCursorPos(&pt))
        printf("ntinput: cursor %ld %ld\n", pt.x, pt.y);
    SetTimer(h, 7, 50, 0);
    UINT_PTR tid = SetTimer(0, 0, 30, timer_proc);   /* (a thread's own, with a procedure: DispatchMessage calls it) */
    printf("ntinput: timers set, the thread's %s\n", tid ? "has an ID" : "failed");
    printf("ntinput: ready\n");
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    printf("ntinput: done\n");
    return 0;
}

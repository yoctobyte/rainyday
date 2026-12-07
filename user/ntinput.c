/* NNT's win32k (ticket 0084, M4): input. A window that says what reaches
   it: button presses and releases (client coordinates, whether it has the
   focus, and the capture: SetCapture, ReleaseCapture), keys (WM_KEYDOWN, and WM_CHAR through
   TranslateMessage), its moves (WM_MOVE: a drag on the caption) and its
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
    case WM_MOVE:
        printf("ntinput: moved %d %d\n", (short)LOWORD(l), (short)HIWORD(l));
        return 0;
    case WM_SIZE:
        printf("ntinput: size %u %d %d\n", (unsigned)w, (short)LOWORD(l), (short)HIWORD(l));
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

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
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
    printf("ntinput: ready\n");
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    printf("ntinput: done\n");
    return 0;
}

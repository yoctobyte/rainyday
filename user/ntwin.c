/* NOT's win32k (ticket 0084, M4): a window, through ReactOS's own user32.
   A class registered, a window made (WM_NCCREATE and WM_CREATE seen in its
   procedure, through win32k's callbacks), its handle, text, rectangles
   and extra bytes read back (user32 reads most of them straight from the
   shared window object), a message posted and dispatched, the window
   destroyed (WM_DESTROY, then IsWindow false).
     x86_64-w64-mingw32-gcc -O2 -o ntwin.exe ntwin.c -luser32 -lkernel32 */
#include <windows.h>
#include <stdio.h>

static int seen_nccreate, seen_create, seen_destroy, seen_user;
static HWND created_hwnd;
static LPARAM create_param;

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCCREATE:
        seen_nccreate++;
        break;
    case WM_CREATE:
        seen_create++;
        created_hwnd = h;
        create_param = (LPARAM)((CREATESTRUCTW *)l)->lpCreateParams;
        return 0;
    case WM_USER + 7:
        seen_user += (int)w;
        return 0;
    case WM_DESTROY:
        seen_destroy++;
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
    wc.lpszClassName = L"NotTest";
    wc.cbWndExtra = 16;
    ATOM a = RegisterClassExW(&wc);
    printf("ntwin: class %s\n", a ? "registered" : "failed");
    if (!a)
        return 1;
    HWND h = CreateWindowExW(0, L"NotTest", L"Hello NOT", WS_OVERLAPPEDWINDOW, 100, 50, 320, 200, 0, 0,
                             wc.hInstance, (LPVOID)0x1234);
    printf("ntwin: window %s\n", h ? "made" : "failed");
    if (!h)
        return 1;
    if (seen_nccreate == 1 && seen_create == 1 && created_hwnd == h && create_param == 0x1234)
        printf("ntwin: WM_NCCREATE and WM_CREATE, with its parameter\n");
    if (IsWindow(h))
        printf("ntwin: IsWindow\n");
    WCHAR t[64];
    if (GetWindowTextW(h, t, 64) == 9 && !lstrcmpW(t, L"Hello NOT"))
        printf("ntwin: its text\n");
    RECT r;
    if (GetWindowRect(h, &r) && r.left == 100 && r.top == 50 && r.right == 420 && r.bottom == 250)
        printf("ntwin: its rectangle\n");
    else
        printf("ntwin: rectangle %ld,%ld %ld,%ld\n", r.left, r.top, r.right, r.bottom);
    /* (the classic frame: 4 each side, an 18 caption) */
    if (GetClientRect(h, &r) && r.left == 0 && r.top == 0 && r.right == 312 && r.bottom == 174)
        printf("ntwin: its client area, inside the frame and caption\n");
    else
        printf("ntwin: client %ld,%ld %ld,%ld\n", r.left, r.top, r.right, r.bottom);
    SetWindowLongPtrW(h, 8, 0x5A5A);
    if (GetWindowLongPtrW(h, 8) == 0x5A5A && (GetWindowLongW(h, GWL_STYLE) & WS_CAPTION) == WS_CAPTION)
        printf("ntwin: its extra bytes and style\n");
    if ((WNDPROC)GetWindowLongPtrW(h, GWLP_WNDPROC) == proc)
        printf("ntwin: its procedure\n");
    if (SendMessageW(h, WM_USER + 7, 2, 0) == 0 && seen_user == 2)
        printf("ntwin: SendMessage\n");
    PostMessageW(h, WM_USER + 7, 3, 0);
    MSG msg;
    if (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE) && msg.hwnd == h && msg.message == WM_USER + 7) {
        DispatchMessageW(&msg);
        if (seen_user == 5)
            printf("ntwin: PostMessage, PeekMessage, DispatchMessage\n");
    }
    if (DestroyWindow(h) && seen_destroy == 1 && !IsWindow(h))
        printf("ntwin: destroyed\n");
    printf("ntwin: done\n");
    return 0;
}

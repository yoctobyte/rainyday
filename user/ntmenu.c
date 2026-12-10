/* NOT's win32k (ticket 0084, M4): menus. A window with a menu bar (File:
   Open, a separator, Check (checked), Exit; Edit: Gray (grayed), Sub with
   Deep) and a context menu (TrackPopupMenuEx, TPM_RETURNCMD, on a right
   click). The model as user32 reads it (counts, strings, states,
   CheckMenuItem's and EnableMenuItem's old states, GetSubMenu), the client
   area made smaller by the bar, the bar's items' places (GetMenuItemRect),
   then what the input does (the display helper's; rulswtest: not-ppm's
   input file): WM_INITMENUPOPUP, WM_COMMAND, TrackPopupMenuEx's answer.
     x86_64-w64-mingw32-gcc -O2 -o ntmenu.exe ntmenu.c -luser32 -lgdi32 -lkernel32 */
#include <windows.h>
#include <stdio.h>

static HMENU ctx;

static int moving;                      /* (after SC_MOVE: its WM_MOVEs said) */
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_INITMENUPOPUP:
        if (HIWORD(l))                  /* (the system menu's) */
            printf("ntmenu: sysinitpopup %d, restore %s\n", GetMenuItemCount((HMENU)w),
                   (GetMenuState((HMENU)w, SC_RESTORE, MF_BYCOMMAND) & MF_GRAYED) ? "grayed" : "enabled");
        else
            printf("ntmenu: initpopup %d\n", GetMenuItemCount((HMENU)w));
        return 0;
    case WM_ENTERMENULOOP:
        printf("ntmenu: enterloop %d\n", (int)w);
        return 0;
    case WM_EXITMENULOOP:
        printf("ntmenu: exitloop %d\n", (int)w);
        return 0;
    case WM_MENUSELECT:
        if (HIWORD(w) == 0xFFFF && !l)
            printf("ntmenu: menuselect closed\n");
        else
            printf("ntmenu: menuselect %u flags %x\n", LOWORD(w), HIWORD(w));
        return 0;
    case WM_SYSCOMMAND:
        printf("ntmenu: syscommand %x\n", (unsigned)(w & 0xFFF0));
        moving = (w & 0xFFF0) == SC_MOVE;
        break;
    case WM_MOVE:
        if (moving)
            printf("ntmenu: moved\n");
        break;
    case WM_COMMAND:
        printf("ntmenu: command %u\n", (unsigned)LOWORD(w));
        return 0;
    case WM_RBUTTONUP: {
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
        ClientToScreen(h, &p);
        int r = TrackPopupMenuEx(ctx, TPM_RETURNCMD, p.x, p.y, h, 0);
        printf("ntmenu: tracked %d\n", r);
        return 0;
    }
    case WM_DESTROY:
        printf("ntmenu: destroy\n");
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
    wc.lpszClassName = L"NotMenu";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc))
        return 1;
    HWND h = CreateWindowExW(0, L"NotMenu", L"Menu in NOT", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 300, 200, 0, 0,
                             wc.hInstance, 0);
    if (!h)
        return 1;
    RECT c0, c1;
    GetClientRect(h, &c0);
    UpdateWindow(h);
    HDC dc = GetDC(h);
    printf("ntmenu: client before %06lx\n", (unsigned long)GetPixel(dc, 100, 50));
    ReleaseDC(h, dc);

    HMENU bar = CreateMenu(), file = CreatePopupMenu(), edit = CreatePopupMenu(), sub = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, 101, L"&Open\tCtrl+O");
    AppendMenuW(file, MF_SEPARATOR, 0, 0);
    AppendMenuW(file, MF_STRING | MF_CHECKED, 103, L"&Check");
    AppendMenuW(file, MF_STRING, 102, L"E&xit");
    AppendMenuW(sub, MF_STRING, 301, L"&Deep");
    AppendMenuW(edit, MF_STRING | MF_GRAYED, 201, L"&Gray");
    AppendMenuW(edit, MF_POPUP, (UINT_PTR)sub, L"&Sub");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"&File");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)edit, L"&Edit");
    ctx = CreatePopupMenu();
    AppendMenuW(ctx, MF_STRING, 501, L"&Alpha");
    AppendMenuW(ctx, MF_STRING, 502, L"&Beta");

    /* the model, as user32 reads it */
    WCHAR s[64] = { 0 };
    int ok = GetMenuItemCount(bar) == 2 && GetMenuItemCount(file) == 4 && GetSubMenu(bar, 0) == file &&
             GetSubMenu(edit, 1) == sub && GetMenuStringW(file, 101, s, 64, MF_BYCOMMAND) == 12 &&
             !lstrcmpW(s, L"&Open\tCtrl+O") && (GetMenuState(file, 103, MF_BYCOMMAND) & MF_CHECKED) &&
             (GetMenuState(file, 1, MF_BYPOSITION) & MF_SEPARATOR) && GetMenuItemID(file, 3) == 102 &&
             (GetMenuState(bar, 301, MF_BYCOMMAND) != (UINT)-1);
    printf("ntmenu: model %s\n", ok ? "ok" : "wrong");
    printf("ntmenu: check was %u, enable was %u\n", (unsigned)CheckMenuItem(file, 103, MF_UNCHECKED),
           (unsigned)EnableMenuItem(edit, 201, MF_ENABLED));
    CheckMenuItem(file, 103, MF_CHECKED);
    EnableMenuItem(edit, 201, MF_GRAYED);
    printf("ntmenu: menu %s\n", SetMenu(h, bar) && GetMenu(h) == bar ? "set" : "not set");
    GetClientRect(h, &c1);
    printf("ntmenu: bar %s\n", c1.bottom > 0 && c1.bottom < c0.bottom ? "made the client smaller" : "took nothing");
    RECT wr, r0, r1;
    GetWindowRect(h, &wr);
    if (GetMenuItemRect(h, bar, 0, &r0) && GetMenuItemRect(h, bar, 1, &r1))
        printf("ntmenu: items %ld %ld %ld\n", (r0.left + r0.right) / 2 - wr.left, (r0.top + r0.bottom) / 2 - wr.top,
               (r1.left + r1.right) / 2 - wr.left);
    UpdateWindow(h);
    dc = GetDC(h);
    printf("ntmenu: client %06lx\n", (unsigned long)GetPixel(dc, 100, 50));
    ReleaseDC(h, dc);
    printf("ntmenu: ready\n");
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    printf("ntmenu: done\n");
    return 0;
}

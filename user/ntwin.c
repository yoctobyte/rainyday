/* NOT's win32k (ticket 0084, M4): a window, through ReactOS's own user32.
   A class registered, a window made (WM_NCCREATE and WM_CREATE seen in its
   procedure, through win32k's callbacks), its handle, text, rectangles
   and extra bytes read back (user32 reads most of them straight from the
   shared window object), a message posted and dispatched, the window
   destroyed (WM_DESTROY, then IsWindow false).
     x86_64-w64-mingw32-gcc -O2 -o ntwin.exe ntwin.c -luser32 -lkernel32 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static int seen_nccreate, seen_create, seen_destroy, seen_user;
static HWND created_hwnd;
static LPARAM create_param;

/* an overlapped window's WM_SIZE: owed till shown (its children visible then); paints: parent before child */
static int sz_early, sz_late, sz_child_vis;
static HWND sz_child;
static char paint_order[8];
static int npaint;
static LRESULT CALLBACK szproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_SIZE) {
        if (!IsWindowVisible(h))
            sz_early++;
        else {
            sz_late++;
            sz_child_vis = sz_child && IsWindowVisible(sz_child);
        }
    }
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        if (npaint < 7)
            paint_order[npaint++] = GetParent(h) ? 'c' : 'p';
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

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

static int sf_sets, sf_kills;
static LRESULT CALLBACK sfproc(HWND h, UINT m, WPARAM w, LPARAM l)  /* (WM_SETFOCUS: the focus set to itself again) */
{
    if (m == WM_SETFOCUS) {
        if (++sf_sets < 50)
            SetFocus(h);
        return 0;
    }
    if (m == WM_KILLFOCUS)
        sf_kills++;
    return DefWindowProcW(h, m, w, l);
}

/* the clipboard's owner in a thread of its own, rendering later (WM_RENDERFORMAT from another thread's
   GetClipboardData) */
static HANDLE late_ready;
static LRESULT CALLBACK late_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_RENDERFORMAT && w == CF_UNICODETEXT) {
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof L"rendered late");
        memcpy(GlobalLock(g), L"rendered late", sizeof L"rendered late");
        GlobalUnlock(g);
        SetClipboardData(CF_UNICODETEXT, g);
        return 0;
    }
    if (m == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI late_owner(void *p)
{
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = late_proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"NtwinLate";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, L"NtwinLate", L"", WS_POPUP, 0, 0, 10, 10, 0, 0, wc.hInstance, 0);
    *(HWND *)p = h;
    if (h && OpenClipboard(h)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, 0);
        CloseClipboard();
    }
    SetEvent(late_ready);
    MSG m;
    while (GetMessageW(&m, 0, 0, 0) > 0)
        DispatchMessageW(&m);
    return 0;
}

static WCHAR nc_seen[64];
static LRESULT CALLBACK nc_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NCCREATE && l) {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)l;
        if (cs->lpszName && !IsBadReadPtr(cs->lpszName, 2))
            lstrcpynW(nc_seen, cs->lpszName, 64);
    }
    return DefWindowProcW(h, m, w, l);
}

static char ansi_seen[64];
static INT_PTR CALLBACK ansi_dlg(HWND d, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_SETTEXT && l)
        lstrcpynA(ansi_seen, (const char *)l, sizeof ansi_seen);
    return m == WM_INITDIALOG;
}

static BOOL CALLBACK prop_seen(HWND w, LPWSTR name, HANDLE data, ULONG_PTR seen)
{
    (void)w, (void)name;
    *(ULONG_PTR *)seen |= data == (HANDLE)0x1234 ? 1 : data == (HANDLE)0x5678 ? 2 : 0x10;
    return TRUE;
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
    /* DeferWindowPos: two children moved at once; a second defer of the same one merged (its size, the first's place) */
    HWND k1 = CreateWindowExW(0, L"STATIC", 0, WS_CHILD, 0, 0, 10, 10, h, 0, 0, 0),
         k2 = CreateWindowExW(0, L"STATIC", 0, WS_CHILD, 0, 0, 10, 10, h, 0, 0, 0);
    HDWP dw = BeginDeferWindowPos(2);
    dw = dw ? DeferWindowPos(dw, k1, 0, 5, 6, 0, 0, SWP_NOSIZE | SWP_NOZORDER) : 0;
    dw = dw ? DeferWindowPos(dw, k2, 0, 30, 40, 50, 60, SWP_NOZORDER) : 0;
    dw = dw ? DeferWindowPos(dw, k1, 0, 0, 0, 20, 21, SWP_NOMOVE | SWP_NOZORDER) : 0;
    BOOL ed = dw && EndDeferWindowPos(dw);
    RECT r1, r2;
    GetWindowRect(k1, &r1), GetWindowRect(k2, &r2);
    MapWindowPoints(0, h, (POINT *)&r1, 2), MapWindowPoints(0, h, (POINT *)&r2, 2);
    if (ed && r1.left == 5 && r1.top == 6 && r1.right == 25 && r1.bottom == 27 && r2.left == 30 && r2.top == 40 &&
        r2.right == 80 && r2.bottom == 100)
        printf("ntwin: DeferWindowPos\n");
    else
        printf("ntwin: defer %d %ld,%ld %ld,%ld; %ld,%ld %ld,%ld\n", ed, r1.left, r1.top, r1.right, r1.bottom, r2.left,
               r2.top, r2.right, r2.bottom);
    /* FindWindow(Ex): by class and title (case ignored), children after one; PostThreadMessage: no window */
    HWND f1 = FindWindowW(L"NotTest", L"hello not"), f2 = FindWindowExW(h, 0, L"STATIC", 0), f3 = FindWindowExW(h, f2, L"STATIC", 0),
         f4 = FindWindowExW(h, f3, L"STATIC", 0), f5 = FindWindowW(L"NoSuchClassHere", 0);
    BOOL pt = PostThreadMessageW(GetCurrentThreadId(), WM_USER + 9, 4, 5), ptbad = PostThreadMessageW(0x7FFFFFF0, WM_USER, 0, 0);
    MSG tm;
    BOOL got = PeekMessageW(&tm, (HWND)-1, WM_USER + 9, WM_USER + 9, PM_REMOVE);
    if (f1 == h && f2 == k1 && f3 == k2 && !f4 && !f5 && pt && !ptbad && got && !tm.hwnd && tm.wParam == 4 && tm.lParam == 5)
        printf("ntwin: FindWindowEx, PostThreadMessage\n");
    else
        printf("ntwin: find %d %p %p (k %p %p) %p %d post %d %d got %d %p\n", f1 == h, (void *)f2, (void *)f3, (void *)k1,
               (void *)k2, (void *)f4, f5 == 0, pt, ptbad, got, (void *)tm.hwnd);
    /* a window's process and thread (QueryWindow), the display's mode, the process opened by its own id */
    DWORD wpid = 0, wtid = GetWindowThreadProcessId(h, &wpid);
    DEVMODEW dm = { .dmSize = sizeof dm };
    BOOL eds = EnumDisplaySettingsW(0, ENUM_CURRENT_SETTINGS, &dm);
    DEVMODEW dm1 = { .dmSize = sizeof dm1 };
    BOOL eds1 = EnumDisplaySettingsW(0, 1, &dm1);
    HANDLE me = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, GetCurrentProcessId());
    DWORD gdi_0 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    HBRUSH own = CreateSolidBrush(RGB(1, 2, 3));   /* (one of its own: what else is there depends on what loaded) */
    DWORD gdi_n = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), user_n = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    DeleteObject(own);
    printf("ntwin: gui resources %lu gdi (%lu before a brush), %lu user\n", gdi_n, gdi_0, user_n);
    if (gdi_n == gdi_0 + 1 && user_n >= 3)      /* (the brush counted; h, k1, k2 at least) */
        printf("ntwin: GetGuiResources\n");
    {
        WNDCLASSEXW sc = { sizeof sc, 0, szproc, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"ntwinsz", 0 };
        RegisterClassExW(&sc);
        HWND p = CreateWindowExW(0, L"ntwinsz", L"sz", WS_OVERLAPPEDWINDOW, 10, 10, 200, 150, 0, 0, 0, 0);
        sz_child = CreateWindowExW(0, L"ntwinsz", 0, WS_CHILD | WS_VISIBLE, 0, 0, 50, 50, p, 0, 0, 0);
        int early = sz_early;           /* (the child's own WM_SIZE at its creation: its parent hidden) */
        ShowWindow(p, SW_SHOWNORMAL);
        MSG pm;
        while (PeekMessageW(&pm, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&pm);
        paint_order[npaint] = 0;
        printf("ntwin: size owed: early %d late %d child visible %d paints %s\n", early, sz_late, sz_child_vis, paint_order);
        if (early == 1 && sz_late == 1 && sz_child_vis && !strncmp(paint_order, "pc", 2))
            printf("ntwin: WM_SIZE at first showing, parents painted first\n");
        DestroyWindow(p);
    }
    {
        BYTE ks[256], k2[256];
        BOOL g1 = GetKeyboardState(ks);
        memcpy(k2, ks, 256);
        k2[VK_SCROLL] ^= 1;
        BOOL s1 = SetKeyboardState(k2);
        int tog = (GetKeyState(VK_SCROLL) & 1) != (ks[VK_SCROLL] & 1);
        SetKeyboardState(ks);
        if (g1 && s1 && tog && (GetKeyState(VK_SCROLL) & 1) == (ks[VK_SCROLL] & 1))
            printf("ntwin: keyboard state read and set\n");
    }
    {   /* SetClassLongPtr: the class's fields as GetClassLongPtr reads them (user32: from the class itself) */
        HBRUSH br = GetSysColorBrush(COLOR_BTNSHADOW);   /* (a handle: user32 reads values under 0x4000 as COLOR_ indexes) */
        HCURSOR cr = LoadCursorW(0, (LPCWSTR)IDC_CROSS);
        ULONG_PTR ob = SetClassLongPtrW(h, GCLP_HBRBACKGROUND, (LONG_PTR)br);
        ULONG_PTR os = SetClassLongPtrW(h, GCL_STYLE, GetClassLongPtrW(h, GCL_STYLE) | CS_DBLCLKS);
        ULONG_PTR oc = SetClassLongPtrW(h, GCLP_HCURSOR, (LONG_PTR)cr);
        int ok = GetClassLongPtrW(h, GCLP_HBRBACKGROUND) == (ULONG_PTR)br && (GetClassLongPtrW(h, GCL_STYLE) & CS_DBLCLKS) &&
                 GetClassLongPtrW(h, GCLP_HCURSOR) == (ULONG_PTR)cr;
        SetClassLongPtrW(h, GCLP_HBRBACKGROUND, ob);
        SetClassLongPtrW(h, GCL_STYLE, os);
        SetClassLongPtrW(h, GCLP_HCURSOR, oc);
        if (ok && GetClassLongPtrW(h, GCLP_HBRBACKGROUND) == ob && GetClassLongPtrW(h, GCL_STYLE) == os)
            printf("ntwin: class longs set\n");
        else
            printf("ntwin: class longs %d: brush %p old %p now %p, style %#lx now %#lx, cursor %p old %p; wnd extra %lu atom %#lx\n",
                   ok, (void *)br, (void *)ob, (void *)GetClassLongPtrW(h, GCLP_HBRBACKGROUND), (unsigned long)os,
                   (unsigned long)GetClassLongPtrW(h, GCL_STYLE), (void *)cr, (void *)oc,
                   (unsigned long)GetClassLongW(h, GCL_CBWNDEXTRA), (unsigned long)GetClassLongW(h, GCW_ATOM));
    }
    {   /* the keyboard layout (US English): scan codes, characters, VkKeyScan */
        BYTE ks[256] = { 0 };
        WCHAR out[4];
        int t1 = ToUnicodeEx('A', 0x1E, ks, out, 4, 0, 0) == 1 && out[0] == 'a';
        ks[VK_SHIFT] = 0x80;
        int t2 = ToUnicodeEx('2', 0x03, ks, out, 4, 0, 0) == 1 && out[0] == '@';
        ks[VK_SHIFT] = 0, ks[VK_CONTROL] = 0x80;
        int t3 = ToUnicodeEx('C', 0x2E, ks, out, 4, 0, 0) == 1 && out[0] == 3;
        int m = MapVirtualKeyW('A', MAPVK_VK_TO_VSC) == 0x1E && MapVirtualKeyW(0x1E, MAPVK_VSC_TO_VK) == 'A' &&
                MapVirtualKeyW('A', MAPVK_VK_TO_CHAR) == 'A' && MapVirtualKeyW(0x36, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT &&
                MapVirtualKeyW(VK_NUMLOCK, MAPVK_VK_TO_VSC) == 0x45;
        int v = VkKeyScanW(L'?') == (0x100 | VK_OEM_2) && VkKeyScanW(L'q') == 'Q';
        printf("ntwin: layout %d%d%d %d %d\n", t1, t2, t3, m, v);
        if (t1 && t2 && t3 && m && v)
            printf("ntwin: keyboard layout right\n");
    }
    {   /* GetGUIThreadInfo: this thread's windows and caret; GetCursorInfo; GetDoubleClickTime */
        CreateCaret(h, 0, 2, 10);
        SetCaretPos(3, 4);
        ShowCaret(h);
        GUITHREADINFO gi = { sizeof gi };
        BOOL got = GetGUIThreadInfo(GetCurrentThreadId(), &gi);
        GUITHREADINFO bad = { 1 };
        BOOL refused = !GetGUIThreadInfo(GetCurrentThreadId(), &bad);
        CURSORINFO ci = { sizeof ci };
        BOOL cur = GetCursorInfo(&ci);
        POINT pt;
        GetCursorPos(&pt);
        DestroyCaret();
        printf("ntwin: gui info %d %d %p/%p %p/%p %p %ld,%ld %lx; cursor %d %lx %ld,%ld; dbl %u blink %u\n", got, refused,
               gi.hwndActive, GetActiveWindow(), gi.hwndFocus, GetFocus(), gi.hwndCaret, gi.rcCaret.left, gi.rcCaret.top,
               gi.flags, cur, ci.flags, ci.ptScreenPos.x, ci.ptScreenPos.y, GetDoubleClickTime(), GetCaretBlinkTime());
        if (got && refused && gi.hwndActive == GetActiveWindow() && gi.hwndFocus == GetFocus() && gi.hwndCaret == h &&
            gi.rcCaret.left == 3 && gi.rcCaret.top == 4 && (gi.flags & GUI_CARETBLINKING) && cur && (ci.flags & CURSOR_SHOWING) &&
            ci.ptScreenPos.x == pt.x && ci.ptScreenPos.y == pt.y && GetDoubleClickTime() == 500 &&
            GetCaretBlinkTime() == 530)
            printf("ntwin: gui thread info, cursor info right\n");
    }
    {   /* a caret's look: none given, the rectangle inverted; PuTTY's, an all-black bitmap: XORs nothing (not seen,
           as on Windows: a caret drawn over its terminal's cells left them inverted) */
        HDC dc = GetDC(h);
        RECT r = { 20, 20, 30, 30 };
        FillRect(dc, &r, (HBRUSH)GetStockObject(WHITE_BRUSH));
        COLORREF before = GetPixel(dc, 21, 21);
        CreateCaret(h, 0, 4, 4);
        SetCaretPos(20, 20);
        ShowCaret(h);
        COLORREF solid = GetPixel(dc, 21, 21);
        DestroyCaret();
        COLORREF gone = GetPixel(dc, 21, 21);
        static const BYTE zero[16];
        HBITMAP bm = CreateBitmap(4, 4, 1, 1, zero);
        CreateCaret(h, bm, 0, 0);
        SetCaretPos(20, 20);
        ShowCaret(h);
        COLORREF blank = GetPixel(dc, 21, 21);
        DestroyCaret();
        DeleteObject(bm);
        ReleaseDC(h, dc);
        printf("ntwin: caret pixels %06lx, solid %06lx, gone %06lx, black bitmap's %06lx\n", before, solid, gone, blank);
        if (before == 0xFFFFFF && solid == 0 && gone == 0xFFFFFF && blank == 0xFFFFFF)
            printf("ntwin: caret drawn as its bitmap\n");
    }
    {   /* CreateWindowExA's title (user32 hands it converted, bAnsi still set) */
        HWND an = CreateWindowExA(0, "Static", "Ansi title", WS_POPUP, 0, 0, 10, 10, 0, 0, 0, 0);
        WCHAR wt[32] = L"";
        char at[32] = "";
        GetWindowTextW(an, wt, 32);
        GetWindowTextA(an, at, 32);
        WNDCLASSW nw = { 0, nc_proc, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"NtNcName" };
        RegisterClassW(&nw);
        HWND nh = CreateWindowExA(0, "NtNcName", "Ansi title", WS_POPUP, 0, 0, 10, 10, 0, 0, 0, 0);
        WCHAR nt[32] = L"";
        GetWindowTextW(nh, nt, 32);
        DestroyWindow(nh);
        char d1[32] = "", d2[32] = "";     /* (when wrong: which path: DefWindowProcA's, the A-W conversion's) */
        LRESULT n1 = DefWindowProcA(an, WM_GETTEXT, 32, (LPARAM)d1);
        WCHAR d5[32] = L"";
        ULONG r5 = 0;
        LONG (WINAPI *mb2u)(WCHAR *, ULONG, ULONG *, const char *, ULONG) =
            (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlMultiByteToUnicodeN");
        LONG s5 = mb2u ? mb2u(d5, sizeof d5, &r5, "Ansi title", 10) : -1;
        WCHAR d3[32] = L"", d4[32] = L"";
        LRESULT n3 = DefWindowProcW(an, WM_GETTEXT, 32, (LPARAM)d3);
        int lw = GetWindowTextLengthW(an), la = GetWindowTextLengthA(an), li = InternalGetWindowText(an, d4, 32);
        WideCharToMultiByte(CP_ACP, 0, wt, -1, d2, 32, 0, 0);
        DestroyWindow(an);
        if (!wcscmp(wt, L"Ansi title") && !strcmp(at, "Ansi title"))
            printf("ntwin: CreateWindowExA's title whole\n");
        else
            printf("ntwin: CreateWindowExA's title \"%ls\" \"%s\" (%02x %02x %02x); DefWindowProcA %d \"%s\"; converted \"%s\"; DefWindowProcW %d \"%ls\" (%04x); lengths %d %d; internal %d \"%ls\"; RtlMultiByteToUnicodeN %lx %lu \"%ls\" (%04x); own class: NCCREATE \"%ls\" (%04x) text \"%ls\"\n",
                   wt, at, (unsigned char)at[0], (unsigned char)at[1], (unsigned char)at[8], (int)n1, d1, d2, (int)n3, d3, d3[0], lw, la, li, d4, (unsigned long)s5, r5, d5, d5[0], nc_seen, nc_seen[0], nt);
    }
    {   /* key names, the keyboard type, the display devices */
        WCHAR k1[16] = L"", k2[16] = L"", k3[16] = L"", k4[4] = L"";
        GetKeyNameTextW(0x1E << 16, k1, 16);
        GetKeyNameTextW(0x1C << 16 | 1 << 24, k2, 16);
        GetKeyNameTextW(0x01 << 16, k3, 16);
        int cut = GetKeyNameTextW(0x39 << 16, k4, 4);   /* ("Space" into 4: 3 and the 0) */
        DISPLAY_DEVICEW dd = { sizeof dd }, mon = { sizeof mon }, none = { sizeof none };
        BOOL e0 = EnumDisplayDevicesW(0, 0, &dd, 0), e1 = EnumDisplayDevicesW(0, 1, &none, 0);
        BOOL em = EnumDisplayDevicesW(dd.DeviceName, 0, &mon, 0);
        printf("ntwin: keys \"%ls\" \"%ls\" \"%ls\" \"%ls\" %d; type %d %d; display %d %d %d \"%ls\" %lx \"%ls\"\n", k1, k2, k3, k4,
               cut, GetKeyboardType(0), GetKeyboardType(2), e0, e1, em, dd.DeviceName, dd.StateFlags, mon.DeviceName);
        if (!wcscmp(k1, L"A") && !wcscmp(k2, L"Num Enter") && !wcscmp(k3, L"Esc") && !wcscmp(k4, L"Spa") && cut == 3 &&
            GetKeyboardType(0) == 4 && GetKeyboardType(2) == 12 && e0 && !e1 && em && !wcscmp(dd.DeviceName, L"\\\\.\\DISPLAY1") &&
            (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) && !wcsncmp(mon.DeviceName, dd.DeviceName, 11))
            printf("ntwin: key names, keyboard type, display devices right\n");
    }
    if (SetWindowContextHelpId(h, 4242) && GetWindowContextHelpId(h) == 4242 && !GetPropW(h, L"SysCH"))
        printf("ntwin: context help id kept\n");
    {   /* EnumProps: NtUserBuildPropList's sizes in bytes, the system property (the help id's) left out (0226) */
        ULONG_PTR seen = 0;
        SetPropW(h, L"rdA", (HANDLE)0x1234);
        SetPropW(h, L"rdB", (HANDLE)0x5678);
        int r = EnumPropsExW(h, prop_seen, (LPARAM)&seen);
        printf("ntwin: enumprops %d %llx heap %d\n", r, (unsigned long long)seen, HeapValidate(GetProcessHeap(), 0, 0));
    }
    {   /* the clipboard: text in as Unicode, out as ANSI too (synthesized); a registered format's bytes, its name */
        DWORD seq0 = GetClipboardSequenceNumber();
        UINT mine = RegisterClipboardFormatW(L"NtwinPrivate");
        BOOL op = OpenClipboard(h), em = EmptyClipboard();
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof L"clip ");
        memcpy(GlobalLock(g), L"clip ", sizeof L"clip ");
        GlobalUnlock(g);
        HANDLE sd = SetClipboardData(CF_UNICODETEXT, g);
        HGLOBAL g2 = GlobalAlloc(GMEM_MOVEABLE, 4);
        *(DWORD *)GlobalLock(g2) = 0xC1C1B0A7;
        GlobalUnlock(g2);
        HANDLE sd2 = SetClipboardData(mine, g2);
        BOOL cl = CloseClipboard();
        BOOL avail = IsClipboardFormatAvailable(CF_TEXT) && IsClipboardFormatAvailable(mine);
        int nf = CountClipboardFormats();
        char ansi[16] = "";
        WCHAR uni[16] = L"";
        DWORD priv = 0;
        UINT first = 0;
        WCHAR fname[32] = L"";
        if (OpenClipboard(0)) {
            HANDLE a = GetClipboardData(CF_TEXT), u = GetClipboardData(CF_UNICODETEXT), p = GetClipboardData(mine);
            if (a) lstrcpynA(ansi, GlobalLock(a), sizeof ansi), GlobalUnlock(a);
            if (u) lstrcpynW(uni, GlobalLock(u), 16), GlobalUnlock(u);
            if (p) priv = *(DWORD *)GlobalLock(p), GlobalUnlock(p);
            first = EnumClipboardFormats(0);
            CloseClipboard();
        }
        GetClipboardFormatNameW(mine, fname, 32);
        printf("ntwin: clipboard %d%d%d%d%d nf %d ansi '%s' priv %lx first %u seq %lu owner %d\n", op, em, sd != 0, sd2 != 0, cl,
               nf, ansi, priv, first, GetClipboardSequenceNumber() - seq0, GetClipboardOwner() == h);
        if (op && em && sd && sd2 && cl && avail && nf >= 4 && !strcmp(ansi, "clip ") && !lstrcmpW(uni, L"clip ") &&
            priv == 0xC1C1B0A7 && first && GetClipboardSequenceNumber() != seq0 && GetClipboardOwner() == h &&
            !lstrcmpW(fname, L"NtwinPrivate"))
            printf("ntwin: clipboard right\n");
    }
    {   /* the clipboard's bitmaps: a CF_BITMAP read as CF_DIB, a CF_DIB as CF_BITMAP (win32k makes the other) */
        HDC sdc = GetDC(0), m = CreateCompatibleDC(sdc);
        HBITMAP b = CreateCompatibleBitmap(sdc, 4, 3);
        HGDIOBJ old = SelectObject(m, b);
        RECT r = { 0, 0, 4, 3 };
        SetLastError(0);
        HGDIOBJ wb = GetStockObject(WHITE_BRUSH), pb = SelectObject(m, wb);
        DWORD pe = GetLastError();
        if (pb)
            SelectObject(m, pb);
        int fr = FillRect(m, &r, wb);
        if (!pb || !fr)
            printf("ntwin: clipboard bitmap's fill: white brush %p, selected %p (error %lu), FillRect %d\n", wb, pb, pe, fr);
        SetPixel(m, 2, 1, RGB(10, 20, 30));
        SelectObject(m, old);
        BOOL put1 = OpenClipboard(h) && EmptyClipboard() && SetClipboardData(CF_BITMAP, b) && CloseClipboard();
        BOOL av1 = IsClipboardFormatAvailable(CF_DIB);
        long dw = 0, dh = 0, dbpp = 0;
        COLORREF dpx = 1, dwh = 1;
        if (OpenClipboard(h)) {
            HANDLE d = GetClipboardData(CF_DIB);
            BITMAPINFOHEADER *bi = d ? GlobalLock(d) : 0;
            if (bi) {
                dw = bi->biWidth, dh = bi->biHeight, dbpp = bi->biBitCount;
                if (bi->biBitCount == 32 && bi->biCompression == BI_RGB && dw == 4 && dh == 3) {
                    DWORD *px = (DWORD *)((BYTE *)bi + bi->biSize);
                    DWORD v = px[(3 - 1 - 1) * 4 + 2], w = px[0];   /* (bottom-up: y 1 is row 1 from the bottom) */
                    dpx = RGB(v >> 16 & 255, v >> 8 & 255, v & 255), dwh = RGB(w >> 16 & 255, w >> 8 & 255, w & 255);
                }
                GlobalUnlock(d);
            }
            CloseClipboard();
        }
        /* a 3x2 24-bit bottom-up DIB: (1,0) (the top row: the last in memory) 200,100,50; the rest black */
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + 2 * 12);
        BYTE *p = GlobalLock(g);
        memset(p, 0, sizeof(BITMAPINFOHEADER) + 2 * 12);
        BITMAPINFOHEADER *hd = (BITMAPINFOHEADER *)p;
        hd->biSize = sizeof *hd, hd->biWidth = 3, hd->biHeight = 2, hd->biPlanes = 1, hd->biBitCount = 24;
        BYTE *top = p + sizeof *hd + 12;
        top[3] = 50, top[4] = 100, top[5] = 200;
        GlobalUnlock(g);
        BOOL put2 = OpenClipboard(h) && EmptyClipboard() && SetClipboardData(CF_DIB, g) && CloseClipboard();
        BOOL av2 = IsClipboardFormatAvailable(CF_BITMAP);
        BITMAP bo = { 0 };
        COLORREF bpx = 1, bblk = 1;
        if (OpenClipboard(h)) {
            HBITMAP cb = GetClipboardData(CF_BITMAP);
            if (cb && GetObjectW(cb, sizeof bo, &bo)) {
                old = SelectObject(m, cb);
                bpx = GetPixel(m, 1, 0), bblk = GetPixel(m, 0, 1);
                SelectObject(m, old);
            }
            CloseClipboard();
        }
        DeleteDC(m);
        ReleaseDC(0, sdc);
        printf("ntwin: clipboard bitmaps %d%d dib %ldx%ld %ld %06lx %06lx; %d%d bitmap %ldx%ld %06lx %06lx\n", put1, av1, dw, dh,
               dbpp, (unsigned long)dpx, (unsigned long)dwh, put2, av2, bo.bmWidth, bo.bmHeight, (unsigned long)bpx,
               (unsigned long)bblk);
        if (put1 && av1 && dw == 4 && dh == 3 && dpx == RGB(10, 20, 30) && dwh == RGB(255, 255, 255) && put2 && av2 &&
            bo.bmWidth == 3 && bo.bmHeight == 2 && bpx == RGB(200, 100, 50) && bblk == 0)
            printf("ntwin: clipboard bitmaps right\n");
    }
    {   /* delayed rendering by another thread's window: this thread's GetClipboardData waits for it */
        HWND lw = 0;
        late_ready = CreateEventW(0, TRUE, FALSE, 0);
        HANDLE th = CreateThread(0, 0, late_owner, &lw, 0, 0);
        WaitForSingleObject(late_ready, 10000);
        WCHAR got[32] = L"";
        if (OpenClipboard(h)) {
            HANDLE u = GetClipboardData(CF_UNICODETEXT);
            if (u)
                lstrcpynW(got, GlobalLock(u), 32), GlobalUnlock(u);
            CloseClipboard();
        }
        if (lw)
            PostMessageW(lw, WM_CLOSE, 0, 0);
        DWORD tw = WaitForSingleObject(th, 10000);
        printf("ntwin: clipboard late [%ls] owner %s, thread %s\n", got, lw ? "made" : "none", tw == WAIT_OBJECT_0 ? "ended" : "still there");
        if (!lstrcmpW(got, L"rendered late") && tw == WAIT_OBJECT_0)
            printf("ntwin: clipboard rendered by another thread\n");
    }
    {   /* a top-level window's title changed (SetWindowText): the host's too (not-ppm's picture by its title) */
        HWND t = CreateWindowExW(0, L"Static", L"Titled first", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 120, 60, 0, 0,
                                 GetModuleHandleW(0), 0);
        BOOL st = t && SetWindowTextW(t, L"Retitled in NOT");
        InvalidateRect(t, 0, TRUE);
        UpdateWindow(t);
        MSG pm;
        while (PeekMessageW(&pm, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&pm);
        GdiFlush();
        Sleep(300);
        printf("ntwin: retitled %d\n", st);
        DestroyWindow(t);
    }
    {   /* a dialog an ANSI caller made (CreateDialogIndirectA): an ANSI window (win32k's IntCreateWindow: the
           creator's kind of user32's own class procedure, DefDlgProcA), its text whole either way (PuTTY's title
           was its first character) */
        static WORD tpl[32];
        DLGTEMPLATE *d = (DLGTEMPLATE *)tpl;
        d->style = WS_POPUP | WS_CAPTION;
        d->cx = 80;
        d->cy = 40;
        HWND dh = CreateDialogIndirectParamA(GetModuleHandleW(0), d, 0, ansi_dlg, 0);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        int procA = dh && GetWindowLongPtrA(dh, GWLP_WNDPROC) == (LONG_PTR)GetProcAddress(u32, "DefDlgProcA");
        SetWindowTextA(dh, "Narrow title");
        WCHAR wt[64] = { 0 };
        GetWindowTextW(dh, wt, 64);
        int narrow = !lstrcmpW(wt, L"Narrow title") && !strcmp(ansi_seen, "Narrow title");
        SetWindowTextW(dh, L"Wide title");
        char at[64] = { 0 };
        GetWindowTextA(dh, at, sizeof at);
        printf("ntwin: ANSI dialog unicode %d DefDlgProcA %d narrow %d wide '%s'\n", dh ? IsWindowUnicode(dh) : -1,
               procA, narrow, at);
        if (dh && !IsWindowUnicode(dh) && procA && narrow && !strcmp(at, "Wide title"))
            printf("ntwin: an ANSI dialog's text right\n");
        DestroyWindow(dh);
    }
    if (wpid == GetCurrentProcessId() && wtid == GetCurrentThreadId() && eds && dm.dmPelsWidth == (DWORD)GetSystemMetrics(SM_CXSCREEN) &&
        dm.dmBitsPerPel == 32 && !eds1 && me)
        printf("ntwin: window's ids, display mode, own process opened\n");
    else
        printf("ntwin: ids %lu/%lu %lu/%lu mode %d %lux%lu %lu; %d; open %p\n", wpid, GetCurrentProcessId(), wtid,
               GetCurrentThreadId(), eds, dm.dmPelsWidth, dm.dmPelsHeight, dm.dmBitsPerPel, eds1, me);
    /* win32k's own classes: ScrollBar (a control: SB_CTL) */
    WNDCLASSEXW sc = { sizeof sc };
    BOOL gci = GetClassInfoExW(0, L"ScrollBar", &sc);
    HWND sb = CreateWindowExW(0, L"ScrollBar", 0, WS_CHILD | WS_VISIBLE | SBS_HORZ, 0, 100, 120, 16, h, 0, 0, 0);
    SCROLLINFO si = { sizeof si, SIF_RANGE | SIF_POS | SIF_PAGE, 0, 50, 10, 20 };
    if (sb)
        SetScrollInfo(sb, SB_CTL, &si, TRUE);
    int sbpos = sb ? GetScrollPos(sb, SB_CTL) : -1;
    if (gci && sb && sbpos == 20 && sc.cbWndExtra > 0)
        printf("ntwin: ScrollBar control\n");
    else
        printf("ntwin: scrollbar %d %p %d %d\n", gci, (void *)sb, sbpos, sc.cbWndExtra);
    if (DestroyWindow(h) && seen_destroy == 1 && !IsWindow(h))
        printf("ntwin: destroyed\n");
    {   /* a local class beside a global one of the name (win32k's: only a local one of the module clashes; for a
           global one any global one); the local one found first */
        WNDCLASSEXW g = { sizeof g }, l;
        g.lpfnWndProc = DefWindowProcW;
        g.hInstance = GetModuleHandleW(0);
        g.lpszClassName = L"NtClash";
        g.style = CS_GLOBALCLASS;
        l = g;
        l.style = 0;
        l.cbWndExtra = 24;
        ATOM ag = RegisterClassExW(&g), al = RegisterClassExW(&l);
        SetLastError(0);
        ATOM al2 = RegisterClassExW(&l);
        DWORD e1 = GetLastError();
        SetLastError(0);
        ATOM ag2 = RegisterClassExW(&g);
        DWORD e2 = GetLastError();
        WNDCLASSEXW q = { sizeof q };
        BOOL gi = GetClassInfoExW(GetModuleHandleW(0), L"NtClash", &q);
        printf("ntwin: class clash %d %d %d %lu %d %lu %d %d\n", !!ag, !!al, !!al2, e1, !!ag2, e2, gi, q.cbWndExtra);
        if (ag && al && !al2 && e1 == ERROR_CLASS_ALREADY_EXISTS && !ag2 && e2 == ERROR_CLASS_ALREADY_EXISTS && gi &&
            q.cbWndExtra == 24)
            printf("ntwin: local class beside a global one\n");
    }
    {   /* hot keys: registered, a keystroke once, the window's id again changes it, unregistered once */
        HWND h = CreateWindowExW(0, L"Static", L"", WS_POPUP, 0, 0, 10, 10, 0, 0, GetModuleHandleW(0), 0);
        BOOL r1 = RegisterHotKey(h, 7, MOD_CONTROL | MOD_ALT, 'K');
        SetLastError(0);
        BOOL r2 = RegisterHotKey(0, 8, MOD_CONTROL | MOD_ALT, 'K');
        DWORD e2 = GetLastError();
        BOOL r3 = RegisterHotKey(h, 7, MOD_CONTROL | MOD_ALT, 'J');
        BOOL r4 = RegisterHotKey(0, 8, MOD_CONTROL | MOD_ALT, 'K');
        BOOL u1 = UnregisterHotKey(h, 7), u0 = UnregisterHotKey(0, 8);
        SetLastError(0);
        BOOL u2 = UnregisterHotKey(h, 7);
        DWORD e3 = GetLastError();
        DestroyWindow(h);
        printf("ntwin: hot keys %d %d %lu %d %d %d %d %d %lu\n", r1, r2, e2, r3, r4, u1, u0, u2, e3);
        if (r1 && !r2 && e2 == 1409 && r3 && r4 && u1 && u0 && !u2 && e3 == 1419)
            printf("ntwin: hot keys registered\n");
    }
    {   /* SetClassLongPtr's menu name (a name, then a resource id) and atom; UnregisterClass: not while its window
           is there, then yes, then no such class */
        WNDCLASSEXW wc = { sizeof wc };
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(0);
        wc.lpszClassName = L"NtMenuCls";
        wc.lpszMenuName = L"FirstMenu";
        ATOM at = RegisterClassExW(&wc);
        HWND h = CreateWindowExW(0, L"NtMenuCls", L"", WS_POPUP, 0, 0, 10, 10, 0, 0, GetModuleHandleW(0), 0);
        SetClassLongPtrW(h, GCLP_MENUNAME, (LONG_PTR)L"SecondMenu");
        const WCHAR *mn = (const WCHAR *)GetClassLongPtrW(h, GCLP_MENUNAME);
        int named = mn && !IsBadReadPtr(mn, 2) && !lstrcmpW(mn, L"SecondMenu");
        SetClassLongPtrW(h, GCLP_MENUNAME, (LONG_PTR)MAKEINTRESOURCEW(5));
        int res = GetClassLongPtrW(h, GCLP_MENUNAME) == 5;
        ULONG_PTR was = SetClassLongPtrW(h, GCW_ATOM, (LONG_PTR)L"NtOtherName");
        ULONG_PTR now = GetClassLongPtrW(h, GCW_ATOM);
        SetLastError(0);
        BOOL u1 = UnregisterClassW(L"NtMenuCls", GetModuleHandleW(0));
        DWORD e1 = GetLastError();
        DestroyWindow(h);
        BOOL u2 = UnregisterClassW(L"NtMenuCls", GetModuleHandleW(0));
        SetLastError(0);
        BOOL u3 = UnregisterClassW(L"NtMenuCls", GetModuleHandleW(0));
        DWORD e3 = GetLastError();
        printf("ntwin: class menu %d %d; atom %d %d; unregister %d %lu %d %d %lu\n", named, res, was == at, now && now != at,
               u1, e1, u2, u3, e3);
        if (named && res && was == at && now && now != at && !u1 && e1 == 1412 && u2 && !u3 && e3 == 1411)
            printf("ntwin: class menu name and atom set, unregistered\n");
    }
    {   /* SetFocus to the window that has it: nothing sent, it returned (a WM_SETFOCUS handler doing so: no loop) */
        WNDCLASSW sc = { 0, sfproc, 0, 0, GetModuleHandleW(0), 0, 0, 0, 0, L"NotSetFocus" };
        RegisterClassW(&sc);
        HWND f = CreateWindowExW(0, L"NotSetFocus", L"sf", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 100, 60, 0, 0,
                                 GetModuleHandleW(0), 0);
        sf_sets = sf_kills = 0;
        HWND before = SetFocus(f), again = SetFocus(f);
        printf("ntwin: focus to itself: %d WM_SETFOCUS, %d WM_KILLFOCUS, again gives %s\n", sf_sets, sf_kills,
               again == f ? "it" : "other");
        if (sf_sets == 1 && sf_kills == 0 && again == f && GetFocus() == f)
            printf("ntwin: focus set to itself again: nothing sent\n");
        (void)before;
        DestroyWindow(f);
    }
    {   /* a window destroyed while a child of it has the caret (an edit focused: the Run dialog closed by Enter):
           the caret's blinking goes on without it, NOT still answering after some blinks */
        HWND p = CreateWindowExW(0, L"Static", L"", WS_POPUP | WS_VISIBLE, 60, 60, 200, 80, 0, 0, GetModuleHandleW(0), 0);
        HWND e = CreateWindowExW(0, L"Edit", L"text", WS_CHILD | WS_VISIBLE, 5, 5, 150, 22, p, 0, GetModuleHandleW(0), 0);
        SetFocus(e);
        Sleep(600);
        BOOL d = DestroyWindow(p);
        Sleep(1300);                    /* (two blinks and more) */
        MSG m;
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        printf("ntwin: caret parent destroyed %d, edit still a window %d, focus on it %d\n", d, IsWindow(e), GetFocus() == e);
        if (d && !IsWindow(e) && GetFocus() != e && IsWindow(GetDesktopWindow()))
            printf("ntwin: caret's window destroyed with its parent\n");
    }
    {   /* GetComboBoxInfo: the combo's own answer (its edit, its list) */
        HWND cp = CreateWindowExW(0, L"Static", L"", WS_POPUP, 10, 10, 200, 150, 0, 0, GetModuleHandleW(0), 0);
        HWND cb = CreateWindowExW(0, L"ComboBox", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWN, 5, 5, 120, 100, cp, 0,
                                  GetModuleHandleW(0), 0);
        COMBOBOXINFO ci = { sizeof ci };
        printf("ntwin: combo %s\n", cb ? "made" : "not made");
        BOOL ok = cb && GetComboBoxInfo(cb, &ci);
        printf("ntwin: combo info %d (%lu), edit %s, list %s\n", ok, GetLastError(), ok && IsWindow(ci.hwndItem) ? "a window" : "none",
               ok && IsWindow(ci.hwndList) ? "a window" : "none");
        if (ok && IsWindow(ci.hwndItem) && IsWindow(ci.hwndList) && ci.hwndCombo == cb)
            printf("ntwin: GetComboBoxInfo\n");
        DestroyWindow(cp);
    }
    {   /* a long text at creation (msiexec's usage, 0097): all of it kept, the class still right */
        static WCHAR big[3001];
        for (int i = 0; i < 3000; i++)
            big[i] = (WCHAR)('a' + i % 26);
        HWND st = CreateWindowExW(0, L"Static", big, WS_POPUP, 10, 10, 200, 50, 0, 0, GetModuleHandleW(0), 0);
        WCHAR cls[32] = { 0 };
        if (st && GetWindowTextLengthW(st) == 3000 && GetClassNameW(st, cls, 32) && !lstrcmpiW(cls, L"Static"))
            printf("ntwin: a long text at creation kept whole\n");
        else
            printf("ntwin: long text: window %p, length %d, class %ls\n", (void *)st, st ? GetWindowTextLengthW(st) : -1, cls);
        if (st)
            DestroyWindow(st);
    }
    printf("ntwin: done\n");
    return 0;
}

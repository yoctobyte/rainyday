/* NOT's win32k (ticket 0084, M4): input. A window that says what reaches
   it: button presses and releases (client coordinates, whether it has the
   focus, and the capture: SetCapture, ReleaseCapture), keys (WM_KEYDOWN, and WM_CHAR through
   TranslateMessage), its moves (WM_MOVE: a drag on the caption) and its
   SystemParametersInfo (the work area, the menu font), SetCursorPos/GetCursorPos,
   sizes (WM_SIZE: maximized by its button, restored by the host's window
   manager, sized by its corner, minimized by its button, restored) and its
   end (the close button: WM_SYSCOMMAND SC_CLOSE, WM_CLOSE, WM_DESTROY).
   Its own hit testing: a child that answers HTTRANSPARENT (the click is
   its parent's) and a band of its client area it calls its caption
   (HTCAPTION: dragged there, it moves).
   The input comes from the display helper (rulswtest: not-ppm's input file).
     x86_64-w64-mingw32-gcc -O2 -o ntinput.exe ntinput.c -luser32 -lgdi32 -lkernel32 */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>

/* a line in one write: msvcrt's printf on an unbuffered stdout writes a byte at a time, and two threads' lines
   (the low-level hooks' thread, the window's) came out mixed */
static int say(const char *f, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    if (n > (int)sizeof b - 1)
        n = sizeof b - 1;
    DWORD w;
    return n > 0 && WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), b, n, &w, 0) ? n : 0;
}
#define printf say

/* the glass: at 120,60 in the client, 60x40; transparent to the pointer */
static LRESULT CALLBACK glass_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (m == WM_LBUTTONDOWN)
        printf("ntinput: the glass clicked\n");
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCHITTEST: {                /* (the client's top right band, y < 20 and x > 200: a caption too) */
        LRESULT r = DefWindowProcW(h, m, w, l);
        POINT p = { (short)LOWORD(l), (short)HIWORD(l) };
        ScreenToClient(h, &p);
        return r == HTCLIENT && p.y < 20 && p.x > 200 ? HTCAPTION : r;
    }
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(l), y = (short)HIWORD(l);
        if (x >= 120 && x < 180 && y >= 60 && y < 100) {
            printf("ntinput: down through the glass\n");
            return 0;
        }
        SetCapture(h);
        printf("ntinput: down %d %d focus %s capture %s\n", x, y,
               GetFocus() == h ? "yes" : "no", GetCapture() == h ? "yes" : "no");
        return 0;
    }
    case WM_LBUTTONUP:
        ReleaseCapture();
        printf("ntinput: up %d %d capture %s\n", (short)LOWORD(l), (short)HIWORD(l), GetCapture() ? "kept" : "released");
        return 0;
    case WM_KEYDOWN:
        printf("ntinput: keydown %x\n", (unsigned)w);
        return 0;
    case 0x0051: {                      /* WM_INPUTLANGCHANGE: the host's layout switched (charset, HKL) */
        HKL list[8];
        WCHAR name[KL_NAMELENGTH] = L"";
        int n = GetKeyboardLayoutList(8, list);
        GetKeyboardLayoutNameW(name);
        printf("ntinput: input language %lx charset %u, now %lx, %d layouts (%lx %lx), name %ls\n", (unsigned long)(ULONG_PTR)l,
               (unsigned)w, (unsigned long)(ULONG_PTR)GetKeyboardLayout(0), n, (unsigned long)(ULONG_PTR)list[0],
               n > 1 ? (unsigned long)(ULONG_PTR)list[1] : 0ul, name);
        BYTE ks[256] = { 0 };           /* (the layout asked: the host's keymap, BKM_KEYMAP) */
        WCHAR u[4] = L"", su[4] = L"", ag[4] = L"";
        int r0 = ToUnicode(0xBA, 0x1A, ks, u, 4, 0);
        ks[VK_SHIFT] = 0x80;
        int r1 = ToUnicode(0xBA, 0x1A, ks, su, 4, 0);
        ks[VK_SHIFT] = 0, ks[VK_CONTROL] = ks[VK_MENU] = 0x80;
        int r2 = ToUnicode('Q', 0x10, ks, ag, 4, 0);
        printf("ntinput: keymap: z %x, @ %x, u-umlaut %x, scan 15 vk %x, vk Z scan %x, vk Z char %x, "
               "oem1 %d %x, shifted %d %x, AltGr+Q %d %x\n", (unsigned)(WORD)VkKeyScanW(L'z'), (unsigned)(WORD)VkKeyScanW(L'@'),
               (unsigned)(WORD)VkKeyScanW(0xFC), MapVirtualKeyW(0x15, MAPVK_VSC_TO_VK), MapVirtualKeyW('Z', MAPVK_VK_TO_VSC),
               MapVirtualKeyW('Z', MAPVK_VK_TO_CHAR), r0, u[0], r1, su[0], r2, ag[0]);
        break;
    }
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

/* WH_KEYBOARD: Z thrown away (its keydown, its char never come); WH_MOUSE: the first click seen */
static int mouse_seen;

static LRESULT CALLBACK kbd_hook(int code, WPARAM w, LPARAM l)
{
    if (code == HC_ACTION && w == 'Z') {
        if (!(l & 0x80000000))
            printf("ntinput: keyboard hook took Z\n");
        return 1;
    }
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK mouse_hook(int code, WPARAM w, LPARAM l)
{
    MOUSEHOOKSTRUCT *m = (MOUSEHOOKSTRUCT *)l;
    if (code == HC_ACTION && w == WM_LBUTTONDOWN && !mouse_seen++)
        printf("ntinput: mouse hook saw a click at %ld %ld, hit %u\n", m->pt.x, m->pt.y, m->wHitTestCode);
    return CallNextHookEx(0, code, w, l);
}

/* WH_KEYBOARD_LL, WH_MOUSE_LL, in a thread of their own: Q thrown away, the first button down seen */
static int ll_seen;

static LRESULT CALLBACK ll_kbd(int code, WPARAM w, LPARAM l)
{
    KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)l;
    if (code == HC_ACTION && k->vkCode == 'Q') {
        if (w == WM_KEYDOWN)
            printf("ntinput: low-level keyboard hook took Q\n");
        return 1;
    }
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK ll_mouse(int code, WPARAM w, LPARAM l)
{
    MSLLHOOKSTRUCT *m = (MSLLHOOKSTRUCT *)l;
    if (code == HC_ACTION && w == WM_LBUTTONDOWN && !ll_seen++)
        printf("ntinput: low-level mouse hook saw a down at %ld %ld\n", m->pt.x, m->pt.y);
    return CallNextHookEx(0, code, w, l);
}

/* NoAct: a popup that will not be activated by a click (MA_NOACTIVATE, as the shell's menus); what it posts on
   a move comes before the press after it (posted before input); TME_LEAVE: told when the pointer goes */
static HWND main_wnd;
static int na_posted, na_tracked;
static LRESULT CALLBACK noact_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_MOUSEACTIVATE:
        printf("ntinput: noact asked, top %s\n", (HWND)w == h ? "itself" : "other");
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE:
        if (!na_tracked) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
            na_tracked = TrackMouseEvent(&t);
            PostMessageW(h, WM_APP, 0, 0);
        }
        break;
    case WM_APP:
        na_posted = 1;
        break;
    case WM_LBUTTONDOWN:
        printf("ntinput: noact down, posted %s, active %s\n", na_posted ? "first" : "after",
               GetActiveWindow() == main_wnd ? "main" : GetActiveWindow() == h ? "noact" : "other");
        break;
    case WM_MOUSELEAVE:
        printf("ntinput: noact left\n");
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI ll_thread(void *p)
{
    (void)p;
    HHOOK k = SetWindowsHookExW(WH_KEYBOARD_LL, ll_kbd, GetModuleHandleW(0), 0);
    HHOOK m = SetWindowsHookExW(WH_MOUSE_LL, ll_mouse, GetModuleHandleW(0), 0);
    printf("ntinput: low-level hooks %s\n", k && m ? "set" : "failed");
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0)
        DispatchMessageW(&msg);
    return 0;
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = proc;
    wc.style = CS_DBLCLKS;
    wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_IBEAM);  /* (the host's text cursor over its client) */
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"NotInput";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc))
        return 1;
    HWND h = CreateWindowExW(0, L"NotInput", L"Input in NOT", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 300, 200, 0, 0,
                             wc.hInstance, 0);
    if (!h)
        return 1;
    WNDCLASSEXW gc = { sizeof gc };
    gc.lpfnWndProc = glass_proc;
    gc.hInstance = wc.hInstance;
    gc.lpszClassName = L"NotGlass";
    gc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    if (!RegisterClassExW(&gc) || !CreateWindowExW(0, L"NotGlass", L"", WS_CHILD | WS_VISIBLE, 120, 60, 60, 40, h, 0,
                                                   wc.hInstance, 0))
        return 1;
    UpdateWindow(h);
    main_wnd = h;
    WNDCLASSEXW nc = { sizeof nc };
    nc.lpfnWndProc = noact_proc;
    nc.hInstance = wc.hInstance;
    nc.lpszClassName = L"NotNoAct";
    nc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    HWND na = RegisterClassExW(&nc) ? CreateWindowExW(WS_EX_TOPMOST, L"NotNoAct", L"NoAct", WS_POPUP | WS_BORDER, 500, 400,
                                                      80, 60, 0, 0, wc.hInstance, 0) : 0;
    if (!na)
        return 1;
    ShowWindow(na, SW_SHOWNOACTIVATE);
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
    CloseHandle(CreateThread(0, 0, ll_thread, 0, 0, 0));
    SetWindowsHookExW(WH_KEYBOARD, kbd_hook, 0, GetCurrentThreadId());
    SetWindowsHookExW(WH_MOUSE, mouse_hook, 0, GetCurrentThreadId());
    printf("ntinput: ready\n");
    MSG msg;
    while (GetMessageW(&msg, 0, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    printf("ntinput: done\n");
    return 0;
}

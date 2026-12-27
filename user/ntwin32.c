/* A 32-bit Windows window program (i386 PE32), 0203's first: through WoW64 and ReactOS's i386 user32 it registers a
   class (8 extra bytes), makes a window (its procedure sees WM_NCCREATE and WM_CREATE, i386 CREATESTRUCTs), sends
   it a message (its procedure answers 42), posts one and gets it in a message loop (an i386 MSG), paints into a memory DC and reads a pixel back, shows a MessageBox (the host's: the test presses OK), keeps a value in its extra bytes and reads it back (user32 reads them
   from win32k's area: the i386 mirror), reads the window's text back (the same), destroys it, ends with 7.
   No C runtime: kernel32 and user32 only. Built by clang-cl and lld-link (tools/rulswtest.sh) */
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef unsigned short WCHAR;
typedef long LRESULT;
typedef LRESULT (__stdcall *WNDPROC)(HANDLE, unsigned, unsigned, long);
typedef struct { unsigned style; WNDPROC proc; int cls_extra, wnd_extra; HANDLE inst, icon, cursor, brush;
                 const WCHAR *menu, *name; } WNDCLASSW;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) HANDLE __stdcall GetModuleHandleW(const WCHAR *);
__declspec(dllimport) unsigned short __stdcall RegisterClassW(const WNDCLASSW *);
__declspec(dllimport) HANDLE __stdcall CreateWindowExW(DWORD, const WCHAR *, const WCHAR *, DWORD, int, int, int, int,
                                                        HANDLE, HANDLE, HANDLE, void *);
__declspec(dllimport) LRESULT __stdcall SendMessageW(HANDLE, unsigned, unsigned, long);
__declspec(dllimport) LRESULT __stdcall DefWindowProcW(HANDLE, unsigned, unsigned, long);
__declspec(dllimport) long __stdcall SetWindowLongW(HANDLE, int, long);
__declspec(dllimport) long __stdcall GetWindowLongW(HANDLE, int);
__declspec(dllimport) int __stdcall GetWindowTextW(HANDLE, WCHAR *, int);
__declspec(dllimport) int __stdcall DestroyWindow(HANDLE);
typedef struct { HANDLE hwnd; unsigned msg; unsigned wp; long lp; DWORD time; long x, y; } MSG;
__declspec(dllimport) int __stdcall PostMessageW(HANDLE, unsigned, unsigned, long);
__declspec(dllimport) int __stdcall GetMessageW(MSG *, HANDLE, unsigned, unsigned);
__declspec(dllimport) LRESULT __stdcall DispatchMessageW(const MSG *);
__declspec(dllimport) int __stdcall TranslateMessage(const MSG *);
typedef struct { long l, t, r, b; } RECT;
__declspec(dllimport) int __stdcall FillRect(HANDLE, const RECT *, HANDLE);
__declspec(dllimport) HANDLE __stdcall CreateCompatibleDC(HANDLE);
__declspec(dllimport) HANDLE __stdcall CreateBitmap(int, int, unsigned, unsigned, const void *);
__declspec(dllimport) HANDLE __stdcall SelectObject(HANDLE, HANDLE);
__declspec(dllimport) HANDLE __stdcall CreateSolidBrush(DWORD);
__declspec(dllimport) DWORD __stdcall GetPixel(HANDLE, int, int);
__declspec(dllimport) DWORD __stdcall SetTextColor(HANDLE, DWORD);
__declspec(dllimport) DWORD __stdcall GetTextColor(HANDLE);
__declspec(dllimport) int __stdcall DeleteObject(HANDLE);
__declspec(dllimport) int __stdcall DeleteDC(HANDLE);
__declspec(dllimport) int __stdcall MessageBoxW(HANDLE, const WCHAR *, const WCHAR *, unsigned);
typedef struct { HANDLE hdc; int erase; RECT paint; int restore, inc; unsigned char reserved[32]; } PAINTSTRUCT;
__declspec(dllimport) HANDLE __stdcall BeginPaint(HANDLE, PAINTSTRUCT *);
__declspec(dllimport) int __stdcall EndPaint(HANDLE, const PAINTSTRUCT *);
__declspec(dllimport) int __stdcall ShowWindow(HANDLE, int);
__declspec(dllimport) int __stdcall UpdateWindow(HANDLE);
typedef LRESULT (__stdcall *HOOKPROC)(int, unsigned, long);
typedef struct { void *params; HANDLE menu, parent, inst; int cy, cx, y, x; long style; const WCHAR *name, *cls;
                 DWORD exstyle; } CREATESTRUCTW;
typedef struct { CREATESTRUCTW *cs; HANDLE after; } CBT_CREATEWNDW;
__declspec(dllimport) HANDLE __stdcall SetWindowsHookExW(int, HOOKPROC, HANDLE, DWORD);
__declspec(dllimport) int __stdcall UnhookWindowsHookEx(HANDLE);
__declspec(dllimport) LRESULT __stdcall CallNextHookEx(HANDLE, int, unsigned, long);
__declspec(dllimport) DWORD __stdcall GetCurrentThreadId(void);
__declspec(dllimport) DWORD __stdcall GetTickCount(void);
typedef struct { DWORD size, flags; HANDLE active, focus, capture, menuowner, movesize, caret; RECT rc; } GUITHREADINFO;
typedef struct { DWORD size, flags; HANDLE cursor; long x, y; } CURSORINFO;
__declspec(dllimport) int __stdcall GetGUIThreadInfo(DWORD, GUITHREADINFO *);
__declspec(dllimport) int __stdcall GetCursorInfo(CURSORINFO *);
__declspec(dllimport) int __stdcall GetKeyboardLayoutList(int, HANDLE *);
__declspec(dllimport) int __stdcall SetPropW(HANDLE, const WCHAR *, HANDLE);
__declspec(dllimport) HANDLE __stdcall GetPropW(HANDLE, const WCHAR *);
typedef int (__stdcall *PROPENUMPROCEXW)(HANDLE, WCHAR *, HANDLE, unsigned long);
__declspec(dllimport) int __stdcall EnumPropsExW(HANDLE, PROPENUMPROCEXW, unsigned long);
__declspec(dllimport) HANDLE __stdcall GetProcessHeap(void);
__declspec(dllimport) int __stdcall HeapValidate(HANDLE, DWORD, const void *);
typedef void (__stdcall *SENDASYNCPROC)(HANDLE, unsigned, DWORD, LRESULT);
__declspec(dllimport) int __stdcall SendMessageCallbackW(HANDLE, unsigned, unsigned, long, SENDASYNCPROC, DWORD);
__declspec(dllimport) int __stdcall PeekMessageW(MSG *, HANDLE, unsigned, unsigned, unsigned);
__declspec(dllimport) int __stdcall GetClientRect(HANDLE, RECT *);
__declspec(dllimport) int __stdcall GetWindowRect(HANDLE, RECT *);
__declspec(dllimport) HANDLE __stdcall FindWindowW(const WCHAR *, const WCHAR *);
__declspec(dllimport) void __stdcall Sleep(DWORD);
__declspec(dllimport) HANDLE __stdcall CreateThread(void *, DWORD, DWORD (__stdcall *)(void *), void *, DWORD, DWORD *);

static void say_n(const char *m, DWORD l)
{
    DWORD n = 0;
    WriteFile(GetStdHandle((DWORD)-11), m, l, &n, 0);
}
#define say(m) say_n(m, sizeof m - 1)

static void hex(const char *what, DWORD v)    /* (a diagnosis line: what=0x...) */
{
    char b[48];
    int n = 0;
    while (*what && n < 30)
        b[n++] = *what++;
    b[n++] = '=';
    for (int i = 7; i >= 0; i--)
        b[n++] = "0123456789abcdef"[v >> (4 * i) & 15];
    b[n++] = '\n';
    say_n(b, (DWORD)n);
}

static int __stdcall prop_seen(HANDLE w, WCHAR *name, HANDLE data, unsigned long seen)
{
    (void)w, (void)name;
    *(unsigned long *)seen |= data == (HANDLE)0x1234 ? 1 : data == (HANDLE)0x5678 ? 2 : 0x10;
    return 1;
}

static int nccreate, create, posted, painted, cbt_seen, getmsg_seen, async_seen;
static HANDLE main_w;

/* SendMessageCallback's: the window, the message, the context, the procedure's result */
static void __stdcall async_cb(HANDLE w, unsigned msg, DWORD ctx, LRESULT r)
{
    if (w == main_w && msg == 0x8001 && ctx == 0x1234 && r == 42)
        async_seen = 1;
}

/* WH_CBT: HCBT_CREATEWND's CBT_CREATEWNDW (its CREATESTRUCTW: the size, the name), a window made smaller */
static LRESULT __stdcall cbt(int code, unsigned wp, long lp)
{
    if (code == 3) {
        CBT_CREATEWNDW *c = (CBT_CREATEWNDW *)lp;
        if (wp && c->cs->cx == 77 && c->cs->cy == 55 && c->cs->name && c->cs->name[0] == 'h' && c->cs->name[1] == 'k')
            cbt_seen = 1, c->cs->cx = 66;
    }
    return CallNextHookEx(0, code, wp, lp);
}

/* WH_GETMESSAGE: the MSG, its lParam changed for the program */
static LRESULT __stdcall getmsg(int code, unsigned wp, long lp)
{
    MSG *m = (MSG *)lp;
    if (code == 0 && m->msg == 0x8003 && m->wp == 9 && m->lp == -4)
        getmsg_seen = 1, m->lp = 12;
    return CallNextHookEx(0, code, wp, lp);
}

static LRESULT __stdcall proc(HANDLE w, unsigned msg, unsigned wp, long lp)
{
    if (msg == 0x0081)                  /* WM_NCCREATE: its CREATESTRUCT's style, as given */
        nccreate = (((DWORD *)lp)[8] & 0x00CF0000) == 0x00CF0000;   /* (win32k adds WS_CLIPSIBLINGS) */
    if (msg == 0x0001)
        create = (((DWORD *)lp)[8] & 0x00CF0000) == 0x00CF0000;
    if (msg == 0x8001)
        return 42;
    if (msg == 0x000F) {                /* WM_PAINT: the client area red (the test reads it in the host's picture) */
        PAINTSTRUCT ps;
        RECT r;
        HANDLE dc = BeginPaint(w, &ps), br = CreateSolidBrush(0x000000FF);
        GetClientRect(w, &r);
        painted = !dc ? 2 : r.r <= 0 ? 3 : !FillRect(dc, &r, br) ? 4 : 1;
        DeleteObject(br);
        EndPaint(w, &ps);
        return 0;
    }
    if (msg == 0x8002 && wp == 5 && lp == -3)
        posted++;
    return DefWindowProcW(w, msg, wp, lp);
}

static const WCHAR box_title[] = { 'B', 'o', 'x', '3', '2', 0 };

void __stdcall start(void)
{
    static const WCHAR cls[] = { 'n', 't', 'w', 'i', 'n', '3', '2', 0 }, title[] = { 'h', 'e', 'l', 'l', 'o', '3', '2', 0 };
    WNDCLASSW wc = { 0, proc, 0, 8, GetModuleHandleW(0), 0, 0, 0, 0, cls };
    if (!RegisterClassW(&wc)) {
        say("ntwin32: RegisterClassW failed\n");
        ExitProcess(1);
    }
    say("ntwin32: class ok\n");
    HANDLE w = CreateWindowExW(0, cls, title, 0x00CF0000, 10, 10, 200, 100, 0, 0, wc.inst, 0);
    if (!w) {
        say("ntwin32: CreateWindowExW failed\n");
        ExitProcess(2);
    }
    say("ntwin32: window ok\n");
    if (nccreate && create)
        say("ntwin32: create messages ok\n");
    if (SendMessageW(w, 0x8001, 0, 0) == 42)
        say("ntwin32: message ok\n");
    SetWindowLongW(w, 4, 0x12345678);
    if (GetWindowLongW(w, 4) == 0x12345678)
        say("ntwin32: extra bytes ok\n");
    WCHAR t[32];
    int n = GetWindowTextW(w, t, 32);
    if (n == 7 && t[0] == 'h' && t[6] == '2')
        say("ntwin32: text ok\n");
    PostMessageW(w, 0x8002, 5, -3);
    MSG m;
    for (int i = 0; i < 10 && !posted && GetMessageW(&m, 0, 0, 0) > 0; i++) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
        if (m.hwnd == w && m.msg == 0x8002 && m.lp == -3 && posted)
            say("ntwin32: message loop ok\n");
    }
    {   /* painting: a memory DC (gdi32's attributes, i386's: NOT's copy), a brush, FillRect (a batched PatBlt) */
        HANDLE dc = CreateCompatibleDC(0), bm = CreateBitmap(16, 16, 1, 32, 0), br = CreateSolidBrush(0x00FF0000);
        RECT r = { 0, 0, 10, 10 };
        SelectObject(dc, bm);
        SetTextColor(dc, 0x00123456);
        if (GetTextColor(dc) == 0x00123456)
            say("ntwin32: dc attributes ok\n");
        else {                          /* (why not: gdi32's view of the DC's handle entry) */
            DWORD peb, *t, pid;
            __asm__ volatile("mov %%fs:0x30, %0" : "=r"(peb));
            __asm__ volatile("mov %%fs:0x20, %0" : "=r"(pid));
            t = *(DWORD **)(peb + 0x94);
            hex("ntwin32: dc", (DWORD)dc);
            hex("ntwin32: pid", pid);
            hex("ntwin32: table", (DWORD)t);
            if (t)
                for (int i = 0; i < 4; i++)
                    hex("ntwin32: entry", t[((DWORD)dc & 0xFFFF) * 4 + i]);
        }
        FillRect(dc, &r, br);
        DWORD px = GetPixel(dc, 5, 5), out = GetPixel(dc, 12, 12);
        if (px == 0x00FF0000 && out != 0x00FF0000)
            say("ntwin32: paint ok\n");
        DeleteDC(dc);
        DeleteObject(bm);
        DeleteObject(br);
    }
    {   /* hooks: WH_CBT on a window's creation, WH_GETMESSAGE on a posted message */
        static const WCHAR hk[] = { 'h', 'k', 0 };
        HANDLE h1 = SetWindowsHookExW(5 /* WH_CBT */, cbt, 0, GetCurrentThreadId());
        HANDLE h2 = SetWindowsHookExW(3 /* WH_GETMESSAGE */, getmsg, 0, GetCurrentThreadId());
        HANDLE w2 = CreateWindowExW(0, cls, hk, 0x00CF0000, 5, 5, 77, 55, 0, 0, wc.inst, 0);
        RECT r2 = { 0 };
        if (w2)
            GetWindowRect(w2, &r2);
        MSG m;
        int got = 0;
        PostMessageW(w, 0x8003, 9, -4);
        while (GetMessageW(&m, 0, 0, 0) > 0)
            if (m.msg == 0x8003) {
                got = m.lp == 12;
                break;
            }
        if (h1 && h2 && cbt_seen && r2.r - r2.l == 66)
            say("ntwin32: cbt hook ok\n");
        else
            hex("ntwin32: cbt hook", (DWORD)(h1 ? 1 : 0) | (h2 ? 2 : 0) | (cbt_seen ? 4 : 0) | (DWORD)(r2.r - r2.l) << 8);
        if (getmsg_seen && got)
            say("ntwin32: getmessage hook ok\n");
        UnhookWindowsHookEx(h1);
        UnhookWindowsHookEx(h2);
        DestroyWindow(w2);
    }
    {   /* SendMessageCallback: its procedure called from the message loop (USER32_CALLBACK_SENDASYNCPROC) */
        MSG m;
        main_w = w;
        SendMessageCallbackW(w, 0x8001, 0, 0, async_cb, 0x1234);
        PostMessageW(w, 0x8006, 0, 0);
        while (!async_seen && GetMessageW(&m, 0, 0, 0) > 0 && m.msg != 0x8006)
            ;
        if (!async_seen)                /* (it may come after the posted one) */
            PeekMessageW(&m, 0, 0, 0, 1);
        if (async_seen)
            say("ntwin32: send callback ok\n");
    }
    {   /* (a measure, not a check: 1000 posted and peeked messages, the win32k call path's cost) */
        MSG m;
        DWORD t0 = GetTickCount();
        for (int i = 0; i < 1000; i++) {
            PostMessageW(w, 0x8004, i, 0);
            PeekMessageW(&m, 0, 0, 0, 1);
        }
        hex("ntwin32: 1000 post+peek ms", GetTickCount() - t0);
    }
    ShowWindow(w, 1);
    UpdateWindow(w);
    if (painted == 1)
        say("ntwin32: painted\n");
    else
        hex("ntwin32: paint step", painted);
    {   /* structures with handles in them: GUITHREADINFO, CURSORINFO, an HKL array (4 bytes each, nothing past it) */
        GUITHREADINFO g = { sizeof g };
        CURSORINFO ci = { sizeof ci };
        HANDLE kl[3] = { 0, 0, (HANDLE)0x5A5A5A5A };
        int ok1 = GetGUIThreadInfo(0, &g) && g.size == sizeof g;
        int ok2 = GetCursorInfo(&ci) && ci.size == sizeof ci;
        int k = GetKeyboardLayoutList(2, kl);
        if (ok1 && ok2 && k >= 1 && kl[0] && kl[2] == (HANDLE)0x5A5A5A5A)
            say("ntwin32: handle structures ok\n");
        else
            hex("ntwin32: handle structures", (DWORD)ok1 | (DWORD)ok2 << 1 | (DWORD)k << 4 | (kl[2] == (HANDLE)0x5A5A5A5A) << 12);
    }
    {   /* window properties: user32's GetProp walks the window's list itself (the i386 mirror's PROPERTYs) */
        static const WCHAR p1[] = { 'r', 'd', '1', 0 }, p2[] = { 'r', 'd', '2', 0 };
        int s1 = SetPropW(w, p1, (HANDLE)0x1234), s2 = SetPropW(w, p2, (HANDLE)0x5678);
        if (s1 && s2 && GetPropW(w, p1) == (HANDLE)0x1234 && GetPropW(w, p2) == (HANDLE)0x5678)
            say("ntwin32: props ok\n");
        else
            hex("ntwin32: props", (DWORD)GetPropW(w, p1));
    }
    {   /* EnumProps: user32's PROPLISTITEMs are 8 bytes here, not 16 (doublecmd32's heap, 0226) */
        unsigned long seen = 0;
        int r = EnumPropsExW(w, prop_seen, (unsigned long)&seen);
        if (r && (seen & 3) == 3 && HeapValidate(GetProcessHeap(), 0, 0))
            say("ntwin32: enumprops ok\n");
        else
            hex("ntwin32: enumprops", (DWORD)seen | (DWORD)r << 8);
    }
    {
        static const WCHAR text[] = { 'h', 'i', 0 };
        say("ntwin32: asking\n");     /* (NOT's MessageBox is the host desktop's: the test presses its OK) */
        if (MessageBoxW(w, text, box_title, 0) == 1)
            say("ntwin32: messagebox ok\n");
    }
    if (DestroyWindow(w))
        say("ntwin32: destroyed\n");
    ExitProcess(7);
}

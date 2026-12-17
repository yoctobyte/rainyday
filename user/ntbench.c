/* ntbench: what NOT's common paths cost, as programs use them (the throughput pass, poke 12-17). Each test runs
   for about a second and prints microseconds per operation:
     null      NtQueryPerformanceCounter (QueryPerformanceCounter): one NT call's round trip through NOT
     textout   TextOutW of 32 characters into a memory DC (GDI text)
     drawtext  DrawTextW of the same in a rectangle, DT_LEFT | DT_SINGLELINE
     bitblt    BitBlt of 200x150 between memory DCs
     wintext   TextOutW into the shown window's DC (GetDC/ReleaseDC round it)
     send      SendMessage to its own window (its wndproc, the same thread)
     xsend     SendMessage to a window of another thread
     post      PostMessage then PeekMessage of it
     create    CreateWindowEx then DestroyWindow of a child
   With NOT_PROF=1 in NOT's environment it asks NOT for its per-call times (OutputDebugString "not-prof-reset" at the
   start, "not-prof-dump" at the end).  ntbench.exe [SECONDS-EACH [TEST]] */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static double secs_each = 1.0;
static LARGE_INTEGER freq;

static double now(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

static const char *only;                /* (argv[2]: that test alone) */

#define BENCH(label, body)                                                          \
    do {                                                                            \
        if (only && strcmp(only, label))                                            \
            break;                                                                  \
        double t0 = now(), t1;                                                      \
        long n = 0;                                                                 \
        do {                                                                        \
            for (int k = 0; k < 16; k++, n++) { body; }                             \
            t1 = now();                                                             \
        } while (t1 - t0 < secs_each);                                              \
        printf("ntbench: %-9s %9.2f us  (%ld in %.2f s)\n", label, (t1 - t0) * 1e6 / (double)n, n, t1 - t0); \
    } while (0)

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_USER + 1)
        return w + 1;
    return DefWindowProcW(h, m, w, l);
}

static HWND other;
static DWORD WINAPI other_thread(void *ev)
{
    other = CreateWindowExW(0, L"ntbench", L"other", WS_OVERLAPPEDWINDOW, 0, 0, 50, 50, 0, 0, 0, 0);
    SetEvent(ev);
    MSG m;
    while (GetMessageW(&m, 0, 0, 0) > 0)
        DispatchMessageW(&m);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc > 1)
        secs_each = atof(argv[1]);
    if (argc > 2)
        only = argv[2];
    QueryPerformanceFrequency(&freq);
    WNDCLASSW wc = { 0, proc, 0, 0, GetModuleHandleW(0), 0, LoadCursorW(0, (LPCWSTR)IDC_ARROW),
                     (HBRUSH)(COLOR_WINDOW + 1), 0, L"ntbench" };
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, L"ntbench", L"ntbench", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 400, 300, 0, 0, 0, 0);
    HANDLE ev = CreateEventW(0, TRUE, FALSE, 0);
    HANDLE th = CreateThread(0, 0, other_thread, ev, 0, 0);
    WaitForSingleObject(ev, 10000);
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);

    HDC screen = GetDC(0), a = CreateCompatibleDC(screen), b = CreateCompatibleDC(screen);
    HBITMAP ba = CreateCompatibleBitmap(screen, 200, 150), bb = CreateCompatibleBitmap(screen, 200, 150);
    SelectObject(a, ba);
    SelectObject(b, bb);
    ReleaseDC(0, screen);
    static const WCHAR text[] = L"The quick brown fox jumps over.";   /* (31 characters and a full stop: 32) */
    RECT r = { 0, 0, 200, 20 };
    LARGE_INTEGER q;

    OutputDebugStringA("not-prof-reset");
    BENCH("null", QueryPerformanceCounter(&q));
    BENCH("textout", TextOutW(a, 0, 0, text, 32));
    BENCH("drawtext", DrawTextW(a, text, 32, &r, DT_LEFT | DT_SINGLELINE));
    BENCH("bitblt", BitBlt(b, 0, 0, 200, 150, a, 0, 0, SRCCOPY));
    static DWORD frame[200 * 150];   /* (a program's own frame, presented: SDL's and Mesa's GDI way) */
    BITMAPINFO bi = { .bmiHeader = { sizeof bi.bmiHeader, 200, -150, 1, 32, BI_RGB } };
    BENCH("stretchdib", StretchDIBits(b, 0, 0, 200, 150, 0, 0, 200, 150, frame, &bi, DIB_RGB_COLORS, SRCCOPY));
    void *dbits = 0;                    /* (a DIB section drawn from: its bits read in, and written back) */
    HBITMAP dib = CreateDIBSection(0, &bi, DIB_RGB_COLORS, &dbits, 0, 0);
    HDC e = CreateCompatibleDC(0);
    SelectObject(e, dib);
    BENCH("dibsection", BitBlt(b, 0, 0, 200, 150, e, 0, 0, SRCCOPY));
    BENCH("wintext", { HDC d = GetDC(w); TextOutW(d, 0, 0, text, 32); ReleaseDC(w, d); });
    BENCH("send", SendMessageW(w, WM_USER + 1, 1, 0));
    BENCH("xsend", SendMessageW(other, WM_USER + 1, 1, 0));
    BENCH("post", { PostMessageW(w, WM_USER + 2, 0, 0); PeekMessageW(&msg, w, WM_USER + 2, WM_USER + 2, PM_REMOVE); });
    BENCH("create", DestroyWindow(CreateWindowExW(0, L"ntbench", 0, WS_CHILD, 0, 0, 10, 10, w, 0, 0, 0)));
    OutputDebugStringA("not-prof-dump");

    PostMessageW(other, WM_QUIT, 0, 0);
    PostThreadMessageW(GetThreadId(th), WM_QUIT, 0, 0);
    WaitForSingleObject(th, 2000);
    printf("ntbench: done\n");
    return 0;
}

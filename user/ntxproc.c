/* ntxproc: messages sent between two processes under NOT (ticket 0084). "ntxproc server" makes a window and
   says its handle; "ntxproc client HWND" sends to it: WM_SETTEXT, WM_GETTEXT (the text copied back),
   WM_COPYDATA (its data copied over), then a notification that ends the server. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_COPYDATA) {
        COPYDATASTRUCT *cd = (COPYDATASTRUCT *)l;
        printf("ntxproc: server copydata %lu %lu %.*s\n", (unsigned long)cd->dwData, (unsigned long)cd->cbData,
               (int)cd->cbData, (const char *)cd->lpData);
        return cd->cbData == 5 && !memcmp(cd->lpData, "hello", 5) ? 77 : 1;
    }
    if (m == WM_USER + 9) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "server")) {
        WNDCLASSW wc = { 0 };
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(0);
        wc.lpszClassName = L"NotXP";
        RegisterClassW(&wc);
        HWND h = CreateWindowExW(0, L"NotXP", L"server", WS_POPUP, 0, 0, 10, 10, 0, 0, wc.hInstance, 0);
        if (!h)
            return 1;
        printf("ntxproc: server %llx\n", (unsigned long long)(ULONG_PTR)h);
        MSG msg;
        while (GetMessageW(&msg, 0, 0, 0) > 0)
            DispatchMessageW(&msg);
        WCHAR t[64];
        GetWindowTextW(h, t, 64);
        printf("ntxproc: server done, its text %ls\n", t);
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "client")) {
        HWND h = (HWND)(ULONG_PTR)strtoull(argv[2], 0, 16);
        LRESULT st = SendMessageW(h, WM_SETTEXT, 0, (LPARAM)L"from the client");
        WCHAR buf[64];
        memset(buf, 0xAA, sizeof buf);
        LRESULT gt = SendMessageW(h, WM_GETTEXT, 64, (LPARAM)buf);
        COPYDATASTRUCT cd = { 42, 5, "hello" };
        LRESULT cr = SendMessageW(h, WM_COPYDATA, 0, (LPARAM)&cd);
        BOOL n = SendNotifyMessageW(h, WM_USER + 9, 0, 0);
        printf("ntxproc: client settext %ld gettext %ld %ls copydata %ld notify %d\n", (long)st, (long)gt, buf, (long)cr, n);
        if (st == 1 && gt == 15 && !lstrcmpW(buf, L"from the client") && cr == 77 && n)
            printf("ntxproc: cross-process sends right\n");
        return 0;
    }
    return 2;
}

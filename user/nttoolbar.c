/* nttoolbar (0154: WinMerge's menu bar is a toolbar of the menu's labels, some garbled): a list-style toolbar of
   eight text buttons, each label given as a string pointer (iString) into one buffer overwritten after each add, as
   a program that builds labels in a scratch buffer does. comctl32 must copy them. Each label read back with
   TB_GETBUTTONTEXT; the window kept shown (NOT_DISPLAY=ppm captures it). Run with a v6 manifest beside it too.
   Prints each and "ok" when all read back right.  nttoolbar.exe [SECONDS] */
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <string.h>

static const WCHAR *nl[] = { L"Bestand", L"Bewerken", L"Beeld", L"Samenvoegen", L"Gereedschap", L"Plugins",
                             L"Venster", L"Help" };

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int secs = argc > 1 ? atoi(argv[1]) : 3;
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);
    WCHAR title[MAX_PATH + 32], *base;
    GetModuleFileNameW(0, title, MAX_PATH);
    base = wcsrchr(title, L'\\') ? wcsrchr(title, L'\\') + 1 : title;
    memmove(title, base, (lstrlenW(base) + 1) * sizeof(WCHAR));
    lstrcatW(title, L" toolbar labels");   /* (each build's window its own picture) */
    HWND top = CreateWindowExW(0, L"STATIC", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 640, 120,
                               0, 0, 0, 0);
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, 0, WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST |
                              CCS_NODIVIDER, 0, 0, 0, 0, top, (HMENU)1, 0, 0);
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(tb, TB_SETBITMAPSIZE, 0, MAKELPARAM(0, 0));
    SendMessageW(tb, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS);
    WCHAR scratch[64];
    for (int i = 0; i < 8; i++) {
        lstrcpyW(scratch, nl[i]);
        TBBUTTON b = { I_IMAGENONE, 100 + i, TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT, { 0 }, 0,
                       (INT_PTR)scratch };
        if (!SendMessageW(tb, TB_ADDBUTTONSW, 1, (LPARAM)&b))
            printf("nttoolbar: TB_ADDBUTTONS %d failed\n", i);
        memset(scratch, 0x5A, sizeof scratch - 2);   /* (the buffer reused: 'Z's then "ZZZ..." until a 0) */
        scratch[63] = 0;
    }
    /* then as WinMerge's CMenuBar on a menu change: every button deleted, the new menu's labels added from heap
       strings (" label ") freed right after, here twice: the 8 labels, then the same again */
    for (int round = 0; round < 2; round++) {
        while (SendMessageW(tb, TB_BUTTONCOUNT, 0, 0) > 0)
            SendMessageW(tb, TB_DELETEBUTTON, 0, 0);
        TBBUTTON bs[8];
        WCHAR *str[8];
        for (int i = 0; i < 8; i++) {
            str[i] = HeapAlloc(GetProcessHeap(), 0, 64 * sizeof(WCHAR));
            lstrcpyW(str[i], nl[i]);
            TBBUTTON b = { I_IMAGENONE, 100 + i, TBSTATE_ENABLED, BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT, { 0 }, 0,
                           (INT_PTR)str[i] };
            bs[i] = b;
        }
        if (!SendMessageW(tb, TB_ADDBUTTONSW, 8, (LPARAM)bs))
            printf("nttoolbar: TB_ADDBUTTONS of 8 failed (round %d)\n", round);
        for (int i = 0; i < 8; i++) {
            memset(str[i], 0x5A, 62 * sizeof(WCHAR));
            HeapFree(GetProcessHeap(), 0, str[i]);
        }
    }
    SendMessageW(tb, TB_AUTOSIZE, 0, 0);
    int ok = 1;
    for (int i = 0; i < 8; i++) {
        WCHAR t[64] = { 0 };
        SendMessageW(tb, TB_GETBUTTONTEXTW, 100 + i, (LPARAM)t);
        char u[64];
        WideCharToMultiByte(CP_UTF8, 0, t, -1, u, sizeof u, 0, 0);
        int good = !lstrcmpW(t, nl[i]);
        ok &= good;
        printf("nttoolbar: button %d \"%s\"%s\n", i, u, good ? "" : "  WRONG");
    }
    UpdateWindow(top);
    DWORD end = GetTickCount() + (DWORD)secs * 1000;
    MSG m;
    while (GetTickCount() < end) {
        while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        Sleep(20);
    }
    printf("nttoolbar: %s\n", ok ? "ok" : "differs");
    return ok ? 0 : 1;
}

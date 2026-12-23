/* ntmenutext: menu item text set and read back (0154: WinMerge's menu bar, a toolbar that reads the menu's labels
   back, showed some of its Dutch labels garbled). A menu bar of eight items in English, relabelled in Dutch from
   the last to the first by SetMenuItemInfoW (MIIM_STRING | MIIM_FTYPE | MIIM_BITMAP | MIIM_ID | MIIM_STATE, as
   WinMerge's), then each label read back by GetMenuStringW and GetMenuItemInfoW (MIIM_STRING, and MIIM_TYPE as WinMerge reads it). Prints each, and "ok" when all
   match. */
#include <windows.h>
#include <stdio.h>

static const WCHAR *en[] = { L"&File", L"&Edit", L"&View", L"&Merge", L"&Tools", L"&Plugins", L"&Window", L"&Help" };
static const WCHAR *nl[] = { L"Bestand", L"Bewerken", L"Beeld", L"Samenvoegen", L"Gereedschap", L"Plugins",
                             L"Venster", L"Help" };

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    HMENU bar = CreateMenu();
    for (int i = 0; i < 8; i++)
        AppendMenuW(bar, MF_POPUP | MF_STRING, (UINT_PTR)CreatePopupMenu(), en[i]);
    for (int i = 7; i >= 0; i--) {
        MENUITEMINFOW mi = { sizeof mi };
        mi.fMask = MIIM_STRING | MIIM_FTYPE | MIIM_BITMAP | MIIM_ID | MIIM_STATE;
        GetMenuItemInfoW(bar, i, TRUE, &mi);   /* (its type, state and id kept: as a program changing only the text) */
        mi.fMask = MIIM_STRING | MIIM_FTYPE | MIIM_BITMAP | MIIM_ID | MIIM_STATE;
        mi.dwTypeData = (LPWSTR)nl[i];
        mi.cch = lstrlenW(nl[i]);
        if (!SetMenuItemInfoW(bar, i, TRUE, &mi))
            printf("ntmenutext: item %d: SetMenuItemInfoW failed (%lu)\n", i, (unsigned long)GetLastError());
    }
    int ok = 1;
    for (int i = 0; i < 8; i++) {
        WCHAR a[64] = { 0 }, b[64] = { 0 };
        int na = GetMenuStringW(bar, i, a, 64, MF_BYPOSITION);
        MENUITEMINFOW mi = { sizeof mi };
        mi.fMask = MIIM_STRING;
        mi.dwTypeData = b;
        mi.cch = 64;
        GetMenuItemInfoW(bar, i, TRUE, &mi);
        WCHAR c3[256] = { 0 };    /* (WinMerge's MenuBar.cpp: MIIM_TYPE | MIIM_STATE | MIIM_SUBMENU, 256 chars) */
        MENUITEMINFOW m3 = { sizeof m3, MIIM_TYPE | MIIM_STATE | MIIM_SUBMENU, MFT_STRING };
        m3.dwTypeData = c3;
        m3.cch = 256;
        GetMenuItemInfoW(bar, i, TRUE, &m3);
        char s3[256];
        WideCharToMultiByte(CP_UTF8, 0, c3, -1, s3, sizeof s3, 0, 0);
        if (lstrcmpW(c3, nl[i]))
            printf("ntmenutext: item %d: MIIM_TYPE gave \"%s\" (cch %u, type %#x)  WRONG\n", i, s3, m3.cch, m3.fType);
        int good = !lstrcmpW(a, nl[i]) && !lstrcmpW(b, nl[i]) && na == lstrlenW(nl[i]) && !lstrcmpW(c3, nl[i]);
        ok &= good;
        char sa[64], sb[64];
        WideCharToMultiByte(CP_UTF8, 0, a, -1, sa, sizeof sa, 0, 0);
        WideCharToMultiByte(CP_UTF8, 0, b, -1, sb, sizeof sb, 0, 0);
        printf("ntmenutext: item %d: \"%s\" (%d) / \"%s\"%s\n", i, sa, na, sb, good ? "" : "  WRONG");
    }
    /* GetMenuBarInfo: the bar (its menu, a rectangle) and its first item, inside it */
    HWND hw = CreateWindowW(L"STATIC", L"ntmenutext", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 500, 300, 0, bar, 0, 0);
    MENUBARINFO bi = { sizeof bi }, ii = { sizeof ii };
    BOOL b0 = GetMenuBarInfo(hw, OBJID_MENU, 0, &bi), b1 = GetMenuBarInfo(hw, OBJID_MENU, 1, &ii);
    int mok = b0 && b1 && bi.hMenu == bar && bi.rcBar.right > bi.rcBar.left && bi.rcBar.bottom > bi.rcBar.top &&
              ii.rcBar.left >= bi.rcBar.left && ii.rcBar.right <= bi.rcBar.right && ii.rcBar.right > ii.rcBar.left;
    printf("ntmenutext: menu bar %d %ld,%ld,%ld,%ld, item 1 %d %ld,%ld,%ld,%ld%s\n", b0, bi.rcBar.left, bi.rcBar.top,
           bi.rcBar.right, bi.rcBar.bottom, b1, ii.rcBar.left, ii.rcBar.top, ii.rcBar.right, ii.rcBar.bottom,
           mok ? "" : "  WRONG");
    ok &= mok;
    DestroyWindow(hw);
    DestroyMenu(bar);
    printf("ntmenutext: %s\n", ok ? "ok" : "differs");
    return ok ? 0 : 1;
}

/* nthost: NOT follows the host's settings (ticket 0117). The suite starts NOT with TZ="CET-1CEST,M3.5.0,M10.5.0/3":
   GetTimeZoneInformation gives that zone (bias -60, CET/CEST, the last Sundays of March and October), GetLocalTime is
   the system time plus 60 or 120 minutes as the zone's id says, and FileTimeToLocalFileTime agrees. And
   LC_TIME=nl_NL.UTF-8 (no LANG): the user's locale Dutch (0x413: decimal comma, d-M-yyyy), the UI language and the
   system's still English. The look: told "settings scheme=dark accent=3584E4 dpi=120" before it starts, the system
   colours are the dark scheme's with that accent (the selection's, GetSysColorBrush's too) and LOGPIXELSY is 120, NOT's own metrics scaled to it (caption 23, not 18); then
   with a window up it says "waiting for a change", is told "scheme=light accent=E01B24" and sees WM_SYSCOLORCHANGE
   and the light scheme with the new accent. */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

static int bad;

static void check(int ok, const char *what)
{
    printf("nthost: %s %s\n", what, ok ? "right" : "WRONG");
    bad += !ok;
}

static int changed;

static LRESULT CALLBACK wproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_SYSCOLORCHANGE)
        changed = 1;
    return DefWindowProcW(w, m, wp, lp);
}

static int brush_is(int i, COLORREF c)
{
    LOGBRUSH lb;
    return GetObjectW(GetSysColorBrush(i), sizeof lb, &lb) == sizeof lb && lb.lbColor == c;
}

static ULONGLONG ft_of(const SYSTEMTIME *st)
{
    FILETIME ft;
    SystemTimeToFileTime(st, &ft);
    return (ULONGLONG)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
}

int main(void)
{
    TIME_ZONE_INFORMATION z;
    DWORD id = GetTimeZoneInformation(&z);
    printf("nthost: zone id %lu bias %ld std %ls %d.%d.%d %d:%02d bias %ld, dst %ls %d.%d.%d %d:%02d bias %ld\n", id, z.Bias,
           z.StandardName, z.StandardDate.wMonth, z.StandardDate.wDay, z.StandardDate.wDayOfWeek, z.StandardDate.wHour,
           z.StandardDate.wMinute, z.StandardBias, z.DaylightName, z.DaylightDate.wMonth, z.DaylightDate.wDay,
           z.DaylightDate.wDayOfWeek, z.DaylightDate.wHour, z.DaylightDate.wMinute, z.DaylightBias);
    check(z.Bias == -60 && !wcscmp(z.StandardName, L"CET") && !wcscmp(z.DaylightName, L"CEST") && z.DaylightBias == -60 &&
              z.StandardDate.wMonth == 10 && z.StandardDate.wDay == 5 && z.StandardDate.wDayOfWeek == 0 &&
              z.StandardDate.wHour == 3 && z.DaylightDate.wMonth == 3 && z.DaylightDate.wDay == 5 &&
              z.DaylightDate.wDayOfWeek == 0 && z.DaylightDate.wHour == 2 && (id == 1 || id == 2),
          "time zone");
    SYSTEMTIME u, l;
    GetSystemTime(&u);
    GetLocalTime(&l);
    LONGLONG d = (LONGLONG)(ft_of(&l) - ft_of(&u)) / 600000000;      /* minutes */
    printf("nthost: local - UTC: %lld minutes\n", d);
    check(d == (id == 2 ? 120 : 60), "local time");
    FILETIME fu, fl;
    SystemTimeToFileTime(&u, &fu);
    FileTimeToLocalFileTime(&fu, &fl);
    LONGLONG d2 = (LONGLONG)(((ULONGLONG)fl.dwHighDateTime << 32 | fl.dwLowDateTime) -
                             ((ULONGLONG)fu.dwHighDateTime << 32 | fu.dwLowDateTime)) / 600000000;
    check(d2 == d, "local file time");
    WCHAR dec[8] = L"", date[32] = L"", mon[32] = L"";
    GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, dec, 8);
    GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SSHORTDATE, date, 32);
    GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SMONTHNAME3, mon, 32);
    printf("nthost: locale %04lx, UI %04x, system %04lx: decimal '%ls', short date '%ls', month 3 '%ls'\n",
           GetUserDefaultLCID(), GetUserDefaultUILanguage(), GetSystemDefaultLCID(), dec, date, mon);
    check(GetUserDefaultLCID() == 0x413 && !wcscmp(dec, L",") && !wcscmp(mon, L"maart"), "user locale");
    check(GetUserDefaultUILanguage() == 0x409 && GetSystemDefaultLCID() == 0x409, "UI language and system locale");
    HDC dc = GetDC(0);
    int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(0, dc);
    printf("nthost: look: window %06lx text %06lx highlight %06lx button %06lx, dpi %d\n", GetSysColor(COLOR_WINDOW),
           GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_BTNFACE), dpi);
    check(GetSysColor(COLOR_WINDOW) == 0x1E1E1E && GetSysColor(COLOR_WINDOWTEXT) == 0xF0F0F0 &&
              GetSysColor(COLOR_HIGHLIGHT) == 0xE48435 && brush_is(COLOR_HIGHLIGHT, 0xE48435) &&
              brush_is(COLOR_WINDOW, 0x1E1E1E),
          "dark scheme with the accent");
    check(dpi == 120, "dpi");
    NONCLIENTMETRICSW ncm = { sizeof ncm };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    printf("nthost: metrics at 120: caption %d scroll %d border %d icon %d, caption font %ld\n", GetSystemMetrics(SM_CYCAPTION),
           GetSystemMetrics(SM_CXVSCROLL), GetSystemMetrics(SM_CXBORDER), GetSystemMetrics(SM_CXICON), ncm.lfCaptionFont.lfHeight);
    check(GetSystemMetrics(SM_CYCAPTION) == 23 && GetSystemMetrics(SM_CXVSCROLL) == 20 && GetSystemMetrics(SM_CXBORDER) == 1 &&
              GetSystemMetrics(SM_CXICON) == 40 && ncm.lfCaptionFont.lfHeight == -14,
          "NOT's metrics scaled to the DPI");
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = wproc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"nthost";
    RegisterClassW(&wc);
    HWND w = CreateWindowW(L"nthost", L"nthost", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 10, 10, 200, 100, 0, 0, wc.hInstance, 0);
    printf("nthost: waiting for a change\n");
    fflush(stdout);
    DWORD until = GetTickCount() + 15000;
    MSG m;
    while (!changed && (int)(until - GetTickCount()) > 0) {
        if (PeekMessageW(&m, 0, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
        else
            MsgWaitForMultipleObjects(0, 0, FALSE, 100, QS_ALLINPUT);
    }
    printf("nthost: changed: told %d, window %06lx highlight %06lx\n", changed, GetSysColor(COLOR_WINDOW),
           GetSysColor(COLOR_HIGHLIGHT));
    check(changed && GetSysColor(COLOR_WINDOW) == 0xFFFFFF && GetSysColor(COLOR_HIGHLIGHT) == 0x241BE0 &&
              brush_is(COLOR_HIGHLIGHT, 0x241BE0),
          "live change");
    printf("nthost: metrics at 96: caption %d scroll %d\n", GetSystemMetrics(SM_CYCAPTION), GetSystemMetrics(SM_CXVSCROLL));
    check(GetSystemMetrics(SM_CYCAPTION) == 18 && GetSystemMetrics(SM_CXVSCROLL) == 16, "metrics back at 96 dpi");
    DestroyWindow(w);
    printf(bad ? "nthost: %d wrong\n" : "nthost: ok\n", bad);
    return bad;
}

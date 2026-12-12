/* nthost: NOT follows the host's settings (ticket 0117). The suite starts NOT with TZ="CET-1CEST,M3.5.0,M10.5.0/3":
   GetTimeZoneInformation gives that zone (bias -60, CET/CEST, the last Sundays of March and October), GetLocalTime is
   the system time plus 60 or 120 minutes as the zone's id says, and FileTimeToLocalFileTime agrees. And
   LC_TIME=nl_NL.UTF-8 (no LANG): the user's locale Dutch (0x413: decimal comma, d-M-yyyy), the UI language and the
   system's still English. */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

static int bad;

static void check(int ok, const char *what)
{
    printf("nthost: %s %s\n", what, ok ? "right" : "WRONG");
    bad += !ok;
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
    printf(bad ? "nthost: %d wrong\n" : "nthost: ok\n", bad);
    return bad;
}
